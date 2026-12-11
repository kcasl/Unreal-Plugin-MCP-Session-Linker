#include "ClaudeSessionLinkerSettings.h"

#include "STerminal.h"
#include "TerminalSettings.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IMainFrameModule.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "ToolMenus.h"

DEFINE_LOG_CATEGORY_STATIC(LogClaudeSessionLinker, Log, All);

#define LOCTEXT_NAMESPACE "ClaudeSessionLinker"

namespace ClaudeSessionLinker
{
	static const FName TerminalTabId(TEXT("Terminal"));
	static const TCHAR* PluginName = TEXT("ClaudeSessionLinker");

	/** Seconds to wait for a Terminal session before giving up on an attach. */
	static constexpr double AttachTimeoutSeconds = 30.0;
	/** A restored Terminal tab that sits behind another tab never paints and never starts its shell; open a new one after this long. */
	static constexpr double OpenNewTabAfterSeconds = 4.0;

	/** Absolute path with forward slashes and no trailing slash, safe inside double quotes in cmd, PowerShell and bash. */
	static FString ToShellPath(const FString& InPath)
	{
		FString Path = FPaths::ConvertRelativePathToFull(InPath);
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (Path.Len() > 3 && Path.EndsWith(TEXT("/")))
		{
			Path.LeftChopInline(1);
		}
		return Path;
	}

	static FString StripDoubleQuotes(FString Value)
	{
		Value.ReplaceInline(TEXT("\""), TEXT(""));
		return Value.TrimStartAndEnd();
	}

	static FString GetStateDir()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ClaudeSessionLinker")));
	}

	static FString GetScriptsDir()
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName);
		const FString BaseDir = Plugin.IsValid() ? Plugin->GetBaseDir() : FPaths::Combine(FPaths::ProjectPluginsDir(), PluginName);
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(BaseDir, TEXT("Resources"), TEXT("Scripts")));
	}

	static FString GetProjectFile()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	}

	static FString GetEngineRoot()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::EngineDir(), TEXT("..")));
	}

	static FString GetSessionName()
	{
		const UClaudeSessionLinkerSettings* Settings = GetDefault<UClaudeSessionLinkerSettings>();
		const FString Name = StripDoubleQuotes(Settings->SessionName);
		return Name.IsEmpty() ? FString::Printf(TEXT("UE-%s"), FApp::GetProjectName()) : Name;
	}

	static FString GetEditorTarget()
	{
		const UClaudeSessionLinkerSettings* Settings = GetDefault<UClaudeSessionLinkerSettings>();
		if (!Settings->EditorTargetOverride.TrimStartAndEnd().IsEmpty())
		{
			return StripDoubleQuotes(Settings->EditorTargetOverride);
		}

		TArray<FString> TargetFiles;
		IFileManager::Get().FindFiles(TargetFiles, *FPaths::Combine(FPaths::GameSourceDir(), TEXT("*Editor.Target.cs")), true, false);
		if (TargetFiles.Num() > 0)
		{
			TargetFiles.Sort();
			return TargetFiles[0].LeftChop(FCString::Strlen(TEXT(".Target.cs")));
		}

		return FString::Printf(TEXT("%sEditor"), FApp::GetProjectName());
	}

	static FString GetBuildConfiguration()
	{
		const FString Configuration = StripDoubleQuotes(GetDefault<UClaudeSessionLinkerSettings>()->BuildConfiguration);
		return Configuration.IsEmpty() ? FString(TEXT("Development")) : Configuration;
	}
}

class FClaudeSessionLinkerModule : public IModuleInterface
{
public:

	virtual void StartupModule() override
	{
		if (IsRunningCommandlet() || !GIsEditor)
		{
			return;
		}

		using namespace ClaudeSessionLinker;

		IFileManager::Get().MakeDirectory(*GetStateDir(), true);
		// A request left over from a previous editor run must not close this one.
		IFileManager::Get().Delete(*GetCloseRequestFile(), false, true, true);
		WriteEditorInfo();

		RegisterConsoleCommands();
		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::RegisterMenus));

		PreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FClaudeSessionLinkerModule::HandleEnginePreExit);

		CloseRequestTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::TickCloseRequestWatcher), 1.0f);

		IMainFrameModule& MainFrame = FModuleManager::LoadModuleChecked<IMainFrameModule>(TEXT("MainFrame"));
		if (MainFrame.IsWindowInitialized())
		{
			HandleMainFrameCreated(nullptr, false);
		}
		else
		{
			MainFrameHandle = MainFrame.OnMainFrameCreationFinished().AddRaw(this, &FClaudeSessionLinkerModule::HandleMainFrameCreated);
		}
	}

	virtual void ShutdownModule() override
	{
		StopTicker(AttachTickerHandle);
		StopTicker(CloseRequestTickerHandle);
		StopTicker(CloseGuardTickerHandle);

		if (MainFrameHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("MainFrame")))
		{
			FModuleManager::GetModuleChecked<IMainFrameModule>(TEXT("MainFrame")).OnMainFrameCreationFinished().Remove(MainFrameHandle);
		}
		MainFrameHandle.Reset();

		FCoreDelegates::OnEnginePreExit.Remove(PreExitHandle);
		PreExitHandle.Reset();

		if (UObjectInitialized())
		{
			UToolMenus::UnRegisterStartupCallback(this);
			UToolMenus::UnregisterOwner(this);
		}

		for (IConsoleObject* Command : ConsoleCommands)
		{
			IConsoleManager::Get().UnregisterConsoleObject(Command);
		}
		ConsoleCommands.Empty();
	}

private:

	// ---------------------------------------------------------------------------------------------
	// Files shared with the PowerShell scripts (all under <Project>/Saved/ClaudeSessionLinker/)
	// ---------------------------------------------------------------------------------------------

	static FString GetCloseRequestFile() { return FPaths::Combine(ClaudeSessionLinker::GetStateDir(), TEXT("close_request.json")); }
	static FString GetEditorInfoFile() { return FPaths::Combine(ClaudeSessionLinker::GetStateDir(), TEXT("editor.json")); }
	static FString GetSessionStateFile() { return FPaths::Combine(ClaudeSessionLinker::GetStateDir(), TEXT("session.json")); }

	/** Tells RebuildAndRestart.ps1 which process to close and how to build and relaunch it. */
	void WriteEditorInfo() const
	{
		using namespace ClaudeSessionLinker;

		TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
		Info->SetNumberField(TEXT("pid"), FPlatformProcess::GetCurrentProcessId());
		Info->SetStringField(TEXT("engineRoot"), GetEngineRoot());
		Info->SetStringField(TEXT("editorExe"), FPaths::ConvertRelativePathToFull(FPlatformProcess::ExecutablePath()));
		Info->SetStringField(TEXT("projectFile"), GetProjectFile());
		Info->SetStringField(TEXT("projectDir"), FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
		Info->SetStringField(TEXT("target"), GetEditorTarget());
		Info->SetStringField(TEXT("configuration"), GetBuildConfiguration());
		Info->SetStringField(TEXT("scriptsDir"), GetScriptsDir());
		Info->SetStringField(TEXT("startedAt"), FDateTime::UtcNow().ToIso8601());

		FString Json;
		const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
		if (FJsonSerializer::Serialize(Info, Writer))
		{
			FFileHelper::SaveStringToFile(Json, *GetEditorInfoFile(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}
	}

	// ---------------------------------------------------------------------------------------------
	// Attaching a Terminal tab to the background session
	// ---------------------------------------------------------------------------------------------

	FString BuildAttachCommand(bool bNewSession) const
	{
		using namespace ClaudeSessionLinker;

		const FString Script = ToShellPath(FPaths::Combine(GetScriptsDir(), TEXT("ClaudeLink.ps1")));
		FString Command = FString::Printf(
			TEXT("powershell -NoProfile -ExecutionPolicy Bypass -File \"%s\" -ProjectDir \"%s\" -ProjectFile \"%s\" -SessionName \"%s\""),
			*Script,
			*ToShellPath(FPaths::ProjectDir()),
			*ToShellPath(GetProjectFile()),
			*GetSessionName());

		const FString ExtraArguments = StripDoubleQuotes(GetDefault<UClaudeSessionLinkerSettings>()->ExtraClaudeArguments);
		if (!ExtraArguments.IsEmpty())
		{
			Command += FString::Printf(TEXT(" -ExtraArgs \"%s\""), *ExtraArguments);
		}
		if (bNewSession)
		{
			Command += TEXT(" -New");
		}
		return Command;
	}

	void HandleMainFrameCreated(TSharedPtr<SWindow> /*InRootWindow*/, bool /*bIsRunningStartupDialog*/)
	{
		if (GetDefault<UClaudeSessionLinkerSettings>()->bAutoAttachOnStartup)
		{
			BeginAttach(/*bForceNewTab*/ false, /*bNewSession*/ false);
		}
	}

	/**
	 * Finds a Terminal whose shell is running (opening a Terminal tab when needed) and types the attach command into it.
	 * Terminal sessions start on their first paint, so this polls instead of acting immediately.
	 */
	void BeginAttach(bool bForceNewTab, bool bNewSession)
	{
		StopTicker(AttachTickerHandle);

		AttachStartTime = FPlatformTime::Seconds();
		bAttachForceNewTab = bForceNewTab;
		bAttachNewSession = bNewSession;
		bAttachTabInvoked = false;

		PreexistingTerminals.Reset();
		if (bForceNewTab)
		{
			for (const TSharedRef<STerminal>& Terminal : STerminal::GetAllInstances())
			{
				PreexistingTerminals.Add(Terminal);
			}
		}

		AttachTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::TickAttach), 0.25f);
	}

	bool TickAttach(float /*DeltaTime*/)
	{
		using namespace ClaudeSessionLinker;

		const double Elapsed = FPlatformTime::Seconds() - AttachStartTime;
		if (Elapsed > AttachTimeoutSeconds)
		{
			UE_LOG(LogClaudeSessionLinker, Warning, TEXT("No running Terminal session after %.0fs; Claude session was not attached. Use Tools > Claude Session Linker > Attach."), AttachTimeoutSeconds);
			AttachTickerHandle.Reset();
			return false;
		}

		const TArray<TSharedRef<STerminal>> Terminals = STerminal::GetAllInstances();
		TSharedPtr<STerminal> Target;
		int32 CandidateCount = 0;
		for (const TSharedRef<STerminal>& Terminal : Terminals)
		{
			const bool bPreexisting = PreexistingTerminals.ContainsByPredicate([&Terminal](const TWeakPtr<STerminal>& Weak)
			{
				return Weak.HasSameObject(&Terminal.Get());
			});
			if (bPreexisting)
			{
				continue;
			}

			++CandidateCount;
			if (Terminal->IsSessionRunning())
			{
				Target = Terminal;
				break;
			}
		}

		if (!Target.IsValid())
		{
			const bool bShouldOpenTab = bAttachForceNewTab
				|| (CandidateCount == 0 && Elapsed > 1.0)
				|| Elapsed > OpenNewTabAfterSeconds;
			if (!bAttachTabInvoked && bShouldOpenTab)
			{
				bAttachTabInvoked = true;
				FGlobalTabmanager::Get()->TryInvokeTab(FTabId(TerminalTabId));
			}
			return true;
		}

		const FString Command = BuildAttachCommand(bAttachNewSession);
		UE_LOG(LogClaudeSessionLinker, Log, TEXT("Attaching Terminal to Claude session: %s"), *Command);
		Target->ExecuteCommand(Command);
		LinkedTerminal = Target;

		AttachTickerHandle.Reset();
		return false;
	}

	void ForgetSession()
	{
		IFileManager::Get().Delete(*GetSessionStateFile(), false, true, true);
		UE_LOG(LogClaudeSessionLinker, Display, TEXT("Forgot the linked Claude session. The background session itself keeps running; stop it with `claude stop <id>` if you no longer need it."));
	}

	// ---------------------------------------------------------------------------------------------
	// Closing the editor on behalf of the linker (rebuild flow)
	// ---------------------------------------------------------------------------------------------

	bool TickCloseRequestWatcher(float /*DeltaTime*/)
	{
		const FString RequestFile = GetCloseRequestFile();
		if (!IFileManager::Get().FileExists(*RequestFile))
		{
			return true;
		}

		IFileManager::Get().Delete(*RequestFile, false, true, true);

		if (GetDefault<UClaudeSessionLinkerSettings>()->bAcceptCloseRequestsFromScript)
		{
			UE_LOG(LogClaudeSessionLinker, Display, TEXT("Close requested by RebuildAndRestart.ps1."));
			RequestLinkerClose(/*bRebuildAfterExit*/ false);
		}
		else
		{
			UE_LOG(LogClaudeSessionLinker, Warning, TEXT("Ignored a close request from RebuildAndRestart.ps1 (disabled in settings)."));
		}
		return true;
	}

	/** Runs the editor's normal close flow (save prompts included). */
	void RequestLinkerClose(bool bRebuildAfterExit)
	{
		if (bCloseInProgress)
		{
			bRebuildOnExit |= bRebuildAfterExit;
			return;
		}

		bCloseInProgress = true;
		bRebuildOnExit = bRebuildAfterExit;

		if (GetDefault<UClaudeSessionLinkerSettings>()->bSkipTerminalActivityPromptOnLinkerClose)
		{
			// The attached terminal is almost always "producing output" while Claude works, which would make the
			// Terminal plugin veto the close with a dialog. The session lives outside the editor, so skip that check
			// for this close only; it is restored below if the close does not happen.
			UTerminalSettings* TerminalSettings = GetMutableDefault<UTerminalSettings>();
			bSavedPreventCloseDuringActivity = TerminalSettings->bPreventCloseDuringActivity;
			TerminalSettings->bPreventCloseDuringActivity = false;
			bTerminalGuardOverridden = true;
		}

		GEngine->DeferredCommands.AddUnique(TEXT("CLOSE_SLATE_MAINFRAME"));

		CloseRequestedTime = FPlatformTime::Seconds();
		StopTicker(CloseGuardTickerHandle);
		CloseGuardTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::TickCloseGuard), 0.5f);
	}

	/** Undoes RequestLinkerClose if the user cancelled the close (e.g. in the save dialog). */
	bool TickCloseGuard(float /*DeltaTime*/)
	{
		if (IsEngineExitRequested())
		{
			CloseGuardTickerHandle.Reset();
			return false;
		}

		const bool bDialogOpen = FSlateApplication::IsInitialized() && FSlateApplication::Get().GetActiveModalWindow().IsValid();
		if (FPlatformTime::Seconds() - CloseRequestedTime < 3.0 || bDialogOpen)
		{
			return true;
		}

		UE_LOG(LogClaudeSessionLinker, Display, TEXT("Editor close was cancelled."));
		RestoreTerminalGuard();
		bCloseInProgress = false;
		bRebuildOnExit = false;
		CloseGuardTickerHandle.Reset();
		return false;
	}

	void RestoreTerminalGuard()
	{
		if (bTerminalGuardOverridden)
		{
			GetMutableDefault<UTerminalSettings>()->bPreventCloseDuringActivity = bSavedPreventCloseDuringActivity;
			bTerminalGuardOverridden = false;
		}
	}

	void HandleEnginePreExit()
	{
		if (bRebuildOnExit)
		{
			bRebuildOnExit = false;
			LaunchRebuildScript();
		}

		IFileManager::Get().Delete(*GetEditorInfoFile(), false, true, true);
	}

	/** Starts RebuildAndRestart.ps1 in its own console window; it waits for this process to exit, builds, then relaunches. */
	void LaunchRebuildScript() const
	{
		using namespace ClaudeSessionLinker;

		const FString Script = ToShellPath(FPaths::Combine(GetScriptsDir(), TEXT("RebuildAndRestart.ps1")));
		const FString Params = FString::Printf(
			TEXT("/c start \"Claude Session Linker - Rebuild\" powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%s\" -ProjectFile \"%s\" -EngineRoot \"%s\" -EditorExe \"%s\" -Target \"%s\" -Configuration \"%s\" -WaitForPid %u -Interactive"),
			*Script,
			*ToShellPath(GetProjectFile()),
			*ToShellPath(GetEngineRoot()),
			*ToShellPath(FPlatformProcess::ExecutablePath()),
			*GetEditorTarget(),
			*GetBuildConfiguration(),
			FPlatformProcess::GetCurrentProcessId());

		FString Shell = FPlatformMisc::GetEnvironmentVariable(TEXT("COMSPEC"));
		if (Shell.IsEmpty())
		{
			Shell = TEXT("cmd.exe");
		}

		UE_LOG(LogClaudeSessionLinker, Display, TEXT("Launching rebuild: %s %s"), *Shell, *Params);
		FProcHandle Handle = FPlatformProcess::CreateProc(*Shell, *Params, /*bLaunchDetached*/ false, /*bLaunchHidden*/ true, /*bLaunchReallyHidden*/ true, nullptr, 0, nullptr, nullptr);
		if (!Handle.IsValid())
		{
			UE_LOG(LogClaudeSessionLinker, Error, TEXT("Failed to launch the rebuild script."));
		}
		FPlatformProcess::CloseProc(Handle);
	}

	// ---------------------------------------------------------------------------------------------
	// Commands and menus
	// ---------------------------------------------------------------------------------------------

	void CommandAttach() { BeginAttach(/*bForceNewTab*/ true, /*bNewSession*/ false); }

	void CommandNewSession()
	{
		ForgetSession();
		BeginAttach(/*bForceNewTab*/ true, /*bNewSession*/ true);
	}

	void CommandRebuildAndRestart() { RequestLinkerClose(/*bRebuildAfterExit*/ true); }

	void RegisterConsoleCommands()
	{
		IConsoleManager& Console = IConsoleManager::Get();
		ConsoleCommands.Add(Console.RegisterConsoleCommand(
			TEXT("ClaudeLink.Attach"),
			TEXT("Open a new Terminal tab attached to this project's Claude background session (created or revived as needed)."),
			FConsoleCommandDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::CommandAttach)));
		ConsoleCommands.Add(Console.RegisterConsoleCommand(
			TEXT("ClaudeLink.NewSession"),
			TEXT("Forget the linked session and start a new Claude background session in a new Terminal tab."),
			FConsoleCommandDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::CommandNewSession)));
		ConsoleCommands.Add(Console.RegisterConsoleCommand(
			TEXT("ClaudeLink.Forget"),
			TEXT("Forget the linked Claude session (the background session keeps running)."),
			FConsoleCommandDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::ForgetSession)));
		ConsoleCommands.Add(Console.RegisterConsoleCommand(
			TEXT("ClaudeLink.RebuildAndRestart"),
			TEXT("Close the editor, build the editor target, and relaunch it. The Claude session survives and is re-attached."),
			FConsoleCommandDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::CommandRebuildAndRestart)));
	}

	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);

		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("ClaudeSessionLinker"), LOCTEXT("SectionLabel", "Claude Session Linker"));

		Section.AddMenuEntry(
			TEXT("ClaudeLinkAttach"),
			LOCTEXT("AttachLabel", "Attach Claude Session"),
			LOCTEXT("AttachTooltip", "Open a new Terminal tab attached to this project's Claude background session."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::CommandAttach)));

		Section.AddMenuEntry(
			TEXT("ClaudeLinkNewSession"),
			LOCTEXT("NewSessionLabel", "Start New Claude Session"),
			LOCTEXT("NewSessionTooltip", "Forget the linked session and start a new background session."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::CommandNewSession)));

		Section.AddMenuEntry(
			TEXT("ClaudeLinkRebuild"),
			LOCTEXT("RebuildLabel", "Rebuild && Restart Editor"),
			LOCTEXT("RebuildTooltip", "Close the editor, build the editor target, and relaunch it. The Claude session keeps running and is re-attached."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::CommandRebuildAndRestart)));
	}

	static void StopTicker(FTSTicker::FDelegateHandle& Handle)
	{
		if (Handle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(Handle);
			Handle.Reset();
		}
	}

	// Attach state
	FTSTicker::FDelegateHandle AttachTickerHandle;
	double AttachStartTime = 0.0;
	bool bAttachForceNewTab = false;
	bool bAttachNewSession = false;
	bool bAttachTabInvoked = false;
	TArray<TWeakPtr<STerminal>> PreexistingTerminals;
	TWeakPtr<STerminal> LinkedTerminal;

	// Close / rebuild state
	FTSTicker::FDelegateHandle CloseRequestTickerHandle;
	FTSTicker::FDelegateHandle CloseGuardTickerHandle;
	double CloseRequestedTime = 0.0;
	bool bCloseInProgress = false;
	bool bRebuildOnExit = false;
	bool bTerminalGuardOverridden = false;
	bool bSavedPreventCloseDuringActivity = true;

	FDelegateHandle MainFrameHandle;
	FDelegateHandle PreExitHandle;
	TArray<IConsoleObject*> ConsoleCommands;
};

IMPLEMENT_MODULE(FClaudeSessionLinkerModule, ClaudeSessionLinker)

#undef LOCTEXT_NAMESPACE
