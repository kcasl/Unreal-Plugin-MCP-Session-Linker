#include "ClaudeEditorRestarter.h"

#include "ClaudeSessionLinkerSettings.h"
#include "ClaudeSessionLinkerUtils.h"

#include "TerminalSettings.h"

#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace UE::ClaudeSessionLinker::Private
{
	/** Editor command behind File > Exit; goes through the save prompts and the CanCloseEditor checks. */
	static const TCHAR* const CloseEditorCommand = TEXT("CLOSE_SLATE_MAINFRAME");

	static constexpr float WatcherIntervalSeconds = 1.0f;
	static constexpr float GuardIntervalSeconds = 0.5f;
	/** Time the close flow gets before a close that has not started counts as cancelled. */
	static constexpr double CloseGraceSeconds = 3.0;

	static void DeleteFileQuietly(const FString& Path)
	{
		IFileManager::Get().Delete(*Path, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	}

	static void RemoveTicker(FTSTicker::FDelegateHandle& Handle)
	{
		if (Handle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(Handle);
			Handle.Reset();
		}
	}
}

void FClaudeEditorRestarter::Initialize()
{
	using namespace UE::ClaudeSessionLinker;
	using namespace UE::ClaudeSessionLinker::Private;

	IFileManager::Get().MakeDirectory(*GetStateDir(), /*Tree*/ true);

	// A request left over from an earlier editor run must not close this one.
	DeleteFileQuietly(GetStateFilePath(StateFile::CloseRequest));
	WriteEditorInfo();

	PreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FClaudeEditorRestarter::HandleEnginePreExit);
	WatcherTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FClaudeEditorRestarter::TickCloseRequestWatcher), WatcherIntervalSeconds);
}

void FClaudeEditorRestarter::Shutdown()
{
	using namespace UE::ClaudeSessionLinker::Private;

	RemoveTicker(WatcherTickerHandle);
	RemoveTicker(GuardTickerHandle);

	FCoreDelegates::OnEnginePreExit.Remove(PreExitHandle);
	PreExitHandle.Reset();
}

void FClaudeEditorRestarter::WriteEditorInfo() const
{
	using namespace UE::ClaudeSessionLinker;

	const TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
	Info->SetNumberField(TEXT("pid"), FPlatformProcess::GetCurrentProcessId());
	Info->SetStringField(TEXT("engineRoot"), GetEngineRoot());
	Info->SetStringField(TEXT("editorExe"), GetEditorExecutable());
	Info->SetStringField(TEXT("projectFile"), GetProjectFile());
	Info->SetStringField(TEXT("projectDir"), FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
	Info->SetStringField(TEXT("target"), GetEditorTarget());
	Info->SetStringField(TEXT("configuration"), GetBuildConfiguration());
	// Lets the rebuild script reject a stale file whose pid now belongs to another process.
	Info->SetStringField(TEXT("startedAt"), FDateTime::UtcNow().ToIso8601());

	FString Json;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
	if (!FJsonSerializer::Serialize(Info, Writer)
		|| !FFileHelper::SaveStringToFile(Json, *GetStateFilePath(StateFile::EditorInfo), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogClaudeSessionLinker, Warning, TEXT("Could not write %s; RebuildAndRestart.ps1 will fall back to searching for the editor process."), StateFile::EditorInfo);
	}
}

bool FClaudeEditorRestarter::TickCloseRequestWatcher(float /*DeltaTime*/)
{
	using namespace UE::ClaudeSessionLinker;

	const FString RequestFile = GetStateFilePath(StateFile::CloseRequest);
	if (!IFileManager::Get().FileExists(*RequestFile))
	{
		return true;
	}

	Private::DeleteFileQuietly(RequestFile);

	if (GetDefault<UClaudeSessionLinkerSettings>()->bAcceptCloseRequestsFromScript)
	{
		UE_LOG(LogClaudeSessionLinker, Display, TEXT("Close requested by %s."), Script::Rebuild);
		RequestClose(/*bRebuildAfterExit*/ false);
	}
	else
	{
		UE_LOG(LogClaudeSessionLinker, Warning, TEXT("Ignored a close request from %s (disabled in Claude Session Linker settings)."), Script::Rebuild);
	}
	return true;
}

void FClaudeEditorRestarter::RequestClose(bool bRebuildAfterExit)
{
	using namespace UE::ClaudeSessionLinker::Private;

	bRebuildOnExit |= bRebuildAfterExit;
	if (bCloseInProgress)
	{
		return;
	}
	bCloseInProgress = true;

	if (GetDefault<UClaudeSessionLinkerSettings>()->bSkipTerminalActivityPromptOnLinkerClose)
	{
		SuspendTerminalActivityPrompt();
	}

	GEngine->DeferredCommands.AddUnique(CloseEditorCommand);

	CloseRequestedTime = FPlatformTime::Seconds();
	RemoveTicker(GuardTickerHandle);
	GuardTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FClaudeEditorRestarter::TickCloseGuard), GuardIntervalSeconds);
}

bool FClaudeEditorRestarter::TickCloseGuard(float /*DeltaTime*/)
{
	using namespace UE::ClaudeSessionLinker::Private;

	if (IsEngineExitRequested())
	{
		GuardTickerHandle.Reset();
		return false;
	}

	// Still in progress: within the grace period, a save dialog is open, or the engine re-queued the close
	// because it is saving, loading, collecting garbage or running a slow task.
	const bool bWithinGrace = FPlatformTime::Seconds() - CloseRequestedTime < CloseGraceSeconds;
	const bool bDialogOpen = FSlateApplication::IsInitialized() && FSlateApplication::Get().GetActiveModalWindow().IsValid();
	const bool bCloseQueued = GEngine && GEngine->DeferredCommands.Contains(CloseEditorCommand);
	if (bWithinGrace || bDialogOpen || bCloseQueued)
	{
		return true;
	}

	UE_LOG(LogClaudeSessionLinker, Display, TEXT("Editor close was cancelled."));
	EndCloseAttempt();
	GuardTickerHandle.Reset();
	return false;
}

void FClaudeEditorRestarter::SuspendTerminalActivityPrompt()
{
	// While Claude works the attached Terminal is nearly always "producing output", so the Terminal plugin would veto
	// the close with a dialog. The Claude session lives outside the editor, so skip that check for this close only.
	UTerminalSettings* TerminalSettings = GetMutableDefault<UTerminalSettings>();
	if (!bTerminalPromptSuspended)
	{
		bSavedPreventCloseDuringActivity = TerminalSettings->bPreventCloseDuringActivity;
		bTerminalPromptSuspended = true;
	}
	TerminalSettings->bPreventCloseDuringActivity = false;
}

void FClaudeEditorRestarter::RestoreTerminalActivityPrompt()
{
	if (bTerminalPromptSuspended)
	{
		GetMutableDefault<UTerminalSettings>()->bPreventCloseDuringActivity = bSavedPreventCloseDuringActivity;
		bTerminalPromptSuspended = false;
	}
}

void FClaudeEditorRestarter::EndCloseAttempt()
{
	RestoreTerminalActivityPrompt();
	bCloseInProgress = false;
	bRebuildOnExit = false;
}

void FClaudeEditorRestarter::HandleEnginePreExit()
{
	using namespace UE::ClaudeSessionLinker;

	if (bRebuildOnExit)
	{
		bRebuildOnExit = false;
		LaunchRebuildScript();
	}

	Private::DeleteFileQuietly(GetStateFilePath(StateFile::EditorInfo));
}

void FClaudeEditorRestarter::LaunchRebuildScript() const
{
	using namespace UE::ClaudeSessionLinker;

	// `start` gives the script its own console window, which outlives this process.
	const FString Params = FString::Printf(
		TEXT("/c start \"Claude Session Linker - Rebuild\" powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%s\" -ProjectFile \"%s\" -EngineRoot \"%s\" -EditorExe \"%s\" -Target \"%s\" -Configuration \"%s\" -WaitForPid %u -Interactive"),
		*ToShellPath(GetScriptPath(Script::Rebuild)),
		*ToShellPath(GetProjectFile()),
		*ToShellPath(GetEngineRoot()),
		*ToShellPath(GetEditorExecutable()),
		*GetEditorTarget(),
		*GetBuildConfiguration(),
		FPlatformProcess::GetCurrentProcessId());

	FString Shell = FPlatformMisc::GetEnvironmentVariable(TEXT("COMSPEC"));
	if (Shell.IsEmpty())
	{
		Shell = TEXT("cmd.exe");
	}

	UE_LOG(LogClaudeSessionLinker, Display, TEXT("Launching rebuild: %s %s"), *Shell, *Params);
	FProcHandle Handle = FPlatformProcess::CreateProc(*Shell, *Params,
		/*bLaunchDetached*/ false, /*bLaunchHidden*/ true, /*bLaunchReallyHidden*/ true,
		/*OutProcessID*/ nullptr, /*PriorityModifier*/ 0, /*OptionalWorkingDirectory*/ nullptr, /*PipeWriteChild*/ nullptr);
	if (!Handle.IsValid())
	{
		UE_LOG(LogClaudeSessionLinker, Error, TEXT("Failed to launch %s."), Script::Rebuild);
		return;
	}
	FPlatformProcess::CloseProc(Handle);
}
