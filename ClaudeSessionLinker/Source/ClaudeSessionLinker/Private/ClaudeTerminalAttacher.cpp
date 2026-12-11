#include "ClaudeTerminalAttacher.h"

#include "ClaudeSessionLinkerSettings.h"
#include "ClaudeSessionLinkerUtils.h"

#include "STerminal.h"

#include "Framework/Docking/TabManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"

namespace UE::ClaudeSessionLinker::Private
{
	/** Tab id registered by the engine's Terminal plugin. */
	static const FName TerminalTabId(TEXT("Terminal"));

	static constexpr float TickIntervalSeconds = 0.25f;
	/** Give up when no Terminal shell is running after this long. */
	static constexpr double TimeoutSeconds = 30.0;
	/** With no Terminal at all, wait this long for the layout to restore one before opening a tab. */
	static constexpr double WaitForRestoredTabSeconds = 1.0;
	/** A restored Terminal tab hidden behind another tab never paints, so its shell never starts; open a new tab after this long. */
	static constexpr double OpenTabAnywaySeconds = 4.0;
}

FClaudeTerminalAttacher::~FClaudeTerminalAttacher()
{
	Cancel();
}

void FClaudeTerminalAttacher::Start(const FOptions& InOptions)
{
	using namespace UE::ClaudeSessionLinker::Private;

	Cancel();

	Options = InOptions;
	StartTime = FPlatformTime::Seconds();
	bTabInvoked = false;

	IgnoredTerminals.Reset();
	if (Options.bNewTerminalTab)
	{
		for (const TSharedRef<STerminal>& Terminal : STerminal::GetAllInstances())
		{
			IgnoredTerminals.Add(Terminal);
		}
	}

	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FClaudeTerminalAttacher::Tick), TickIntervalSeconds);
}

void FClaudeTerminalAttacher::Cancel()
{
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}
}

bool FClaudeTerminalAttacher::Tick(float /*DeltaTime*/)
{
	using namespace UE::ClaudeSessionLinker::Private;

	const double Elapsed = FPlatformTime::Seconds() - StartTime;
	if (Elapsed > TimeoutSeconds)
	{
		UE_LOG(LogClaudeSessionLinker, Warning,
			TEXT("No Terminal shell was running after %.0fs, so the Claude session was not attached. Use Tools > Claude Session Linker > Attach Claude Session."),
			TimeoutSeconds);
		TickerHandle.Reset();
		return false;
	}

	int32 UsableCount = 0;
	const TSharedPtr<STerminal> Terminal = FindUsableTerminal(UsableCount);
	if (!Terminal.IsValid())
	{
		const bool bShouldOpenTab = Options.bNewTerminalTab
			|| (UsableCount == 0 && Elapsed > WaitForRestoredTabSeconds)
			|| Elapsed > OpenTabAnywaySeconds;
		if (bShouldOpenTab && !bTabInvoked)
		{
			bTabInvoked = true;
			FGlobalTabmanager::Get()->TryInvokeTab(FTabId(TerminalTabId));
		}
		return true;
	}

	const FString Command = BuildAttachCommand();
	UE_LOG(LogClaudeSessionLinker, Log, TEXT("Attaching Terminal to the Claude session: %s"), *Command);
	Terminal->ExecuteCommand(Command);

	TickerHandle.Reset();
	return false;
}

TSharedPtr<STerminal> FClaudeTerminalAttacher::FindUsableTerminal(int32& OutUsableCount) const
{
	OutUsableCount = 0;
	for (const TSharedRef<STerminal>& Terminal : STerminal::GetAllInstances())
	{
		const bool bIgnored = IgnoredTerminals.ContainsByPredicate([&Terminal](const TWeakPtr<STerminal>& Ignored)
		{
			return Ignored.HasSameObject(&Terminal.Get());
		});
		if (bIgnored)
		{
			continue;
		}

		++OutUsableCount;
		if (Terminal->IsSessionRunning())
		{
			return Terminal;
		}
	}
	return nullptr;
}

FString FClaudeTerminalAttacher::BuildAttachCommand() const
{
	using namespace UE::ClaudeSessionLinker;

	// `powershell -File` works whichever shell the Terminal runs (cmd, PowerShell or bash).
	FString Command = FString::Printf(
		TEXT("powershell -NoProfile -ExecutionPolicy Bypass -File \"%s\" -ProjectDir \"%s\" -ProjectFile \"%s\" -SessionName \"%s\""),
		*ToShellPath(GetScriptPath(Script::Link)),
		*ToShellPath(FPaths::ProjectDir()),
		*ToShellPath(GetProjectFile()),
		*GetSessionName());

	const FString ExtraArguments = SanitizeArgument(GetDefault<UClaudeSessionLinkerSettings>()->ExtraClaudeArguments);
	if (!ExtraArguments.IsEmpty())
	{
		Command += FString::Printf(TEXT(" -ExtraArgs \"%s\""), *ExtraArguments);
	}
	if (Options.bNewSession)
	{
		Command += TEXT(" -New");
	}
	return Command;
}
