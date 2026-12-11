#pragma once

#include "Engine/DeveloperSettings.h"

#include "ClaudeSessionLinkerSettings.generated.h"

/**
 * Per-user settings for Claude Session Linker.
 * Editor Preferences > Plugins > Claude Session Linker.
 */
UCLASS(config=EditorPerProjectUserSettings, meta=(DisplayName="Claude Session Linker"))
class UClaudeSessionLinkerSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:

	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	/** When the editor starts, open (or reuse) a Terminal tab and attach it to this project's Claude background session. */
	UPROPERTY(Config, EditAnywhere, Category="Session")
	bool bAutoAttachOnStartup = true;

	/** Name given to the background session when it is first created. Empty: "UE-<ProjectName>". */
	UPROPERTY(Config, EditAnywhere, Category="Session")
	FString SessionName;

	/** Extra arguments passed to `claude --bg` when a new session is created, e.g. "--permission-mode acceptEdits". Double quotes are not allowed. */
	UPROPERTY(Config, EditAnywhere, Category="Session")
	FString ExtraClaudeArguments;

	/**
	 * When the linker itself closes the editor (Rebuild & Restart, or a close request from the rebuild script),
	 * skip the Terminal plugin's "terminal is producing output" confirmation. The Claude session lives outside
	 * the editor, so closing the terminal does not lose it.
	 */
	UPROPERTY(Config, EditAnywhere, Category="Rebuild")
	bool bSkipTerminalActivityPromptOnLinkerClose = true;

	/** Accept close requests written by RebuildAndRestart.ps1 (lets Claude close the editor before a full build). */
	UPROPERTY(Config, EditAnywhere, Category="Rebuild")
	bool bAcceptCloseRequestsFromScript = true;

	/** Editor target to build. Empty: the first Source/*Editor.Target.cs, else "<ProjectName>Editor". */
	UPROPERTY(Config, EditAnywhere, Category="Rebuild")
	FString EditorTargetOverride;

	/** Build configuration used by Rebuild & Restart. */
	UPROPERTY(Config, EditAnywhere, Category="Rebuild")
	FString BuildConfiguration = TEXT("Development");
};
