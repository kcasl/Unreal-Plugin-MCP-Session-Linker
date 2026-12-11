#include "ClaudeSessionLinkerUtils.h"

#include "ClaudeSessionLinkerSettings.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"

DEFINE_LOG_CATEGORY(LogClaudeSessionLinker);

namespace UE::ClaudeSessionLinker
{
	static const TCHAR* const PluginName = TEXT("ClaudeSessionLinker");

	FString ToShellPath(const FString& InPath)
	{
		FString Path = FPaths::ConvertRelativePathToFull(InPath);
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		// Keep the slash of a drive root ("D:/").
		while (Path.Len() > 3 && Path.EndsWith(TEXT("/")))
		{
			Path.LeftChopInline(1);
		}
		return Path;
	}

	FString SanitizeArgument(const FString& Value)
	{
		return Value.Replace(TEXT("\""), TEXT("")).TrimStartAndEnd();
	}

	FString GetStateDir()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ClaudeSessionLinker")));
	}

	FString GetStateFilePath(const TCHAR* FileName)
	{
		return FPaths::Combine(GetStateDir(), FileName);
	}

	FString GetScriptPath(const TCHAR* ScriptName)
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName);
		const FString BaseDir = Plugin.IsValid() ? Plugin->GetBaseDir() : FPaths::Combine(FPaths::ProjectPluginsDir(), PluginName);
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(BaseDir, TEXT("Resources"), TEXT("Scripts"), ScriptName));
	}

	FString GetProjectFile()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	}

	FString GetEngineRoot()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::EngineDir(), TEXT("..")));
	}

	FString GetEditorExecutable()
	{
		return FPaths::ConvertRelativePathToFull(FPlatformProcess::ExecutablePath());
	}

	bool ProjectHasSourceCode()
	{
		TArray<FString> TargetFiles;
		IFileManager::Get().FindFiles(TargetFiles, *FPaths::Combine(FPaths::GameSourceDir(), TEXT("*.Target.cs")), true, false);
		return TargetFiles.Num() > 0;
	}

	FString GetSessionName()
	{
		const FString Name = SanitizeArgument(GetDefault<UClaudeSessionLinkerSettings>()->SessionName);
		return Name.IsEmpty() ? FString::Printf(TEXT("UE-%s"), FApp::GetProjectName()) : Name;
	}

	FString GetEditorTarget()
	{
		const FString Override = SanitizeArgument(GetDefault<UClaudeSessionLinkerSettings>()->EditorTargetOverride);
		if (!Override.IsEmpty())
		{
			return Override;
		}

		static const FString TargetSuffix = TEXT(".Target.cs");
		TArray<FString> TargetFiles;
		IFileManager::Get().FindFiles(TargetFiles, *FPaths::Combine(FPaths::GameSourceDir(), TEXT("*Editor") + TargetSuffix), true, false);
		if (TargetFiles.Num() > 0)
		{
			TargetFiles.Sort();
			return TargetFiles[0].LeftChop(TargetSuffix.Len());
		}

		return FString::Printf(TEXT("%sEditor"), FApp::GetProjectName());
	}

	FString GetBuildConfiguration()
	{
		const FString Configuration = SanitizeArgument(GetDefault<UClaudeSessionLinkerSettings>()->BuildConfiguration);
		return Configuration.IsEmpty() ? FString(TEXT("Development")) : Configuration;
	}
}
