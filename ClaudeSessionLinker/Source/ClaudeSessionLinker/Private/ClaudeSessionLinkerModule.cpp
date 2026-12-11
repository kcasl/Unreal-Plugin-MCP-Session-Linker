#include "ClaudeEditorRestarter.h"
#include "ClaudeSessionLinkerSettings.h"
#include "ClaudeSessionLinkerUtils.h"
#include "ClaudeTerminalAttacher.h"

#include "Framework/Notifications/NotificationManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IMainFrameModule.h"
#include "Misc/App.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "ClaudeSessionLinker"

/**
 * Keeps the Claude Code session outside the editor (as a Claude background session) and re-attaches it to the
 * in-editor Terminal whenever the editor starts.
 */
class FClaudeSessionLinkerModule : public IModuleInterface
{
public:

	virtual void StartupModule() override
	{
		if (IsRunningCommandlet() || !GIsEditor)
		{
			return;
		}
		bActive = true;

		Restarter.Initialize();
		RegisterConsoleCommands();
		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FClaudeSessionLinkerModule::RegisterMenus));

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
		if (!bActive)
		{
			return;
		}
		bActive = false;

		Attacher.Cancel();
		Restarter.Shutdown();

		if (MainFrameHandle.IsValid())
		{
			if (IMainFrameModule* MainFrame = FModuleManager::GetModulePtr<IMainFrameModule>(TEXT("MainFrame")))
			{
				MainFrame->OnMainFrameCreationFinished().Remove(MainFrameHandle);
			}
			MainFrameHandle.Reset();
		}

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

	void HandleMainFrameCreated(TSharedPtr<SWindow> /*RootWindow*/, bool /*bIsRunningStartupDialog*/)
	{
		// Automation and CI runs must not spawn Claude sessions.
		if (FApp::IsUnattended())
		{
			return;
		}

		if (GetDefault<UClaudeSessionLinkerSettings>()->bAutoAttachOnStartup)
		{
			Attacher.Start({ /*bNewTerminalTab*/ false, /*bNewSession*/ false });
		}
	}

	// ---------------------------------------------------------------------------------------------
	// Commands
	// ---------------------------------------------------------------------------------------------

	void Attach()
	{
		Attacher.Start({ /*bNewTerminalTab*/ true, /*bNewSession*/ false });
	}

	void StartNewSession()
	{
		ForgetSession();
		Attacher.Start({ /*bNewTerminalTab*/ true, /*bNewSession*/ true });
	}

	void ForgetSession()
	{
		using namespace UE::ClaudeSessionLinker;

		IFileManager::Get().Delete(*GetStateFilePath(StateFile::Session), false, true, true);
		UE_LOG(LogClaudeSessionLinker, Display, TEXT("Forgot the linked Claude session. The background session keeps running; stop it with `claude stop <id>` if you no longer need it."));
	}

	void RebuildAndRestart()
	{
		if (!UE::ClaudeSessionLinker::ProjectHasSourceCode())
		{
			const FText Message = LOCTEXT("NoSourceCode", "Rebuild & Restart needs a C++ project: no *.Target.cs was found in the Source folder.");
			UE_LOG(LogClaudeSessionLinker, Warning, TEXT("%s"), *Message.ToString());
			FNotificationInfo Info(Message);
			Info.ExpireDuration = 6.0f;
			FSlateNotificationManager::Get().AddNotification(Info);
			return;
		}

		Restarter.RequestClose(/*bRebuildAfterExit*/ true);
	}

	void RegisterConsoleCommands()
	{
		struct FCommand
		{
			const TCHAR* Name;
			const TCHAR* Help;
			void (FClaudeSessionLinkerModule::*Handler)();
		};

		const FCommand Commands[] =
		{
			{ TEXT("ClaudeLink.Attach"), TEXT("Open a new Terminal tab attached to this project's Claude background session (created or revived as needed)."), &FClaudeSessionLinkerModule::Attach },
			{ TEXT("ClaudeLink.NewSession"), TEXT("Forget the linked session and start a new Claude background session in a new Terminal tab."), &FClaudeSessionLinkerModule::StartNewSession },
			{ TEXT("ClaudeLink.Forget"), TEXT("Forget the linked Claude session (the background session keeps running)."), &FClaudeSessionLinkerModule::ForgetSession },
			{ TEXT("ClaudeLink.RebuildAndRestart"), TEXT("Close the editor, build the editor target and relaunch it. The Claude session survives and is re-attached."), &FClaudeSessionLinkerModule::RebuildAndRestart },
		};

		for (const FCommand& Command : Commands)
		{
			ConsoleCommands.Add(IConsoleManager::Get().RegisterConsoleCommand(
				Command.Name, Command.Help, FConsoleCommandDelegate::CreateRaw(this, Command.Handler), ECVF_Default));
		}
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
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::Attach)));

		Section.AddMenuEntry(
			TEXT("ClaudeLinkNewSession"),
			LOCTEXT("NewSessionLabel", "Start New Claude Session"),
			LOCTEXT("NewSessionTooltip", "Forget the linked session and start a new background session."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::StartNewSession)));

		Section.AddMenuEntry(
			TEXT("ClaudeLinkRebuild"),
			LOCTEXT("RebuildLabel", "Rebuild && Restart Editor"),
			LOCTEXT("RebuildTooltip", "Close the editor, build the editor target and relaunch it. The Claude session keeps running and is re-attached."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateRaw(this, &FClaudeSessionLinkerModule::RebuildAndRestart)));
	}

	bool bActive = false;
	FClaudeTerminalAttacher Attacher;
	FClaudeEditorRestarter Restarter;
	FDelegateHandle MainFrameHandle;
	TArray<IConsoleObject*> ConsoleCommands;
};

IMPLEMENT_MODULE(FClaudeSessionLinkerModule, ClaudeSessionLinker)

#undef LOCTEXT_NAMESPACE
