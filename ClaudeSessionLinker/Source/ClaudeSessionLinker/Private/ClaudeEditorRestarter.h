#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"

/**
 * Closes the editor on behalf of the linker and, for Rebuild & Restart, hands over to RebuildAndRestart.ps1.
 *
 * - Publishes editor.json so the rebuild script knows which process to close and how to build/relaunch it.
 * - Watches for close_request.json, written by the rebuild script when Claude starts a rebuild.
 * - Runs the editor's normal close flow (save prompts included) and undoes its own changes if the user cancels.
 */
class FClaudeEditorRestarter
{
public:

	void Initialize();
	void Shutdown();

	/** Starts the editor's close flow. With bRebuildAfterExit the rebuild script is launched once the editor exits. */
	void RequestClose(bool bRebuildAfterExit);

private:

	void WriteEditorInfo() const;

	bool TickCloseRequestWatcher(float DeltaTime);
	bool TickCloseGuard(float DeltaTime);

	void SuspendTerminalActivityPrompt();
	void RestoreTerminalActivityPrompt();
	void EndCloseAttempt();

	void HandleEnginePreExit();
	void LaunchRebuildScript() const;

	FTSTicker::FDelegateHandle WatcherTickerHandle;
	FTSTicker::FDelegateHandle GuardTickerHandle;
	FDelegateHandle PreExitHandle;

	double CloseRequestedTime = 0.0;
	bool bCloseInProgress = false;
	bool bRebuildOnExit = false;

	bool bTerminalPromptSuspended = false;
	bool bSavedPreventCloseDuringActivity = true;
};
