#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"

class STerminal;

/**
 * Types the ClaudeLink.ps1 attach command into an in-editor Terminal.
 *
 * Terminal shells start on the widget's first paint, so the attacher polls until a Terminal is running,
 * opening a Terminal tab itself when none shows up.
 */
class FClaudeTerminalAttacher
{
public:

	struct FOptions
	{
		/** Always use a newly opened Terminal tab instead of one that already exists (e.g. restored by the layout). */
		bool bNewTerminalTab = false;
		/** Start a new Claude background session instead of re-attaching to the linked one. */
		bool bNewSession = false;
	};

	~FClaudeTerminalAttacher();

	/** Starts (or restarts) an attach attempt. */
	void Start(const FOptions& InOptions);

	void Cancel();

private:

	bool Tick(float DeltaTime);

	/** First Terminal with a running shell that this attempt may use, or null. Counts the usable Terminals. */
	TSharedPtr<STerminal> FindUsableTerminal(int32& OutUsableCount) const;

	FString BuildAttachCommand() const;

	FOptions Options;
	FTSTicker::FDelegateHandle TickerHandle;
	double StartTime = 0.0;
	bool bTabInvoked = false;

	/** Terminals that existed before a bNewTerminalTab attempt started; they are skipped. */
	TArray<TWeakPtr<STerminal>> IgnoredTerminals;
};
