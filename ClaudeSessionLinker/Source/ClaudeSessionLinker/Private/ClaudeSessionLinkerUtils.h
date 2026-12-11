#pragma once

#include "CoreMinimal.h"

DECLARE_LOG_CATEGORY_EXTERN(LogClaudeSessionLinker, Log, All);

/** Paths, names and settings shared by the plugin and its PowerShell scripts. */
namespace UE::ClaudeSessionLinker
{
	/** Files under <Project>/Saved/ClaudeSessionLinker/ that the scripts also read or write. */
	namespace StateFile
	{
		inline constexpr const TCHAR* Session = TEXT("session.json");
		inline constexpr const TCHAR* EditorInfo = TEXT("editor.json");
		inline constexpr const TCHAR* CloseRequest = TEXT("close_request.json");
	}

	/** Scripts under <Plugin>/Resources/Scripts/. */
	namespace Script
	{
		inline constexpr const TCHAR* Link = TEXT("ClaudeLink.ps1");
		inline constexpr const TCHAR* Rebuild = TEXT("RebuildAndRestart.ps1");
	}

	/** Absolute path with forward slashes and no trailing slash, safe inside double quotes in cmd, PowerShell and bash. */
	FString ToShellPath(const FString& InPath);

	/** Removes double quotes (which would break the quoted command line) and surrounding whitespace. */
	FString SanitizeArgument(const FString& Value);

	FString GetStateDir();
	FString GetStateFilePath(const TCHAR* FileName);
	FString GetScriptPath(const TCHAR* ScriptName);

	FString GetProjectFile();
	FString GetEngineRoot();
	FString GetEditorExecutable();
	bool ProjectHasSourceCode();

	/** Settings with their fallbacks applied. */
	FString GetSessionName();
	FString GetEditorTarget();
	FString GetBuildConfiguration();
}
