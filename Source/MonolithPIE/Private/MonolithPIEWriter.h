#pragma once

#include "CoreMinimal.h"
#include "Containers/Queue.h"
#include "HAL/Runnable.h"
#include <atomic>

class FRunnableThread;
class FEvent;

/** One bounded, FIFO, value-only writer per session. No UObject is ever sent to this thread. */
class FMonolithPIEWriter final : public FRunnable
{
public:
	explicit FMonolithPIEWriter(FString Directory);
	~FMonolithPIEWriter();
	bool Start();
	bool Enqueue(const FString& FileName, FString Text, bool bTerminal = false);
	void RequestFinish();
	bool IsFinished() const { return Finished.load(); }
	FString GetError() const;
	virtual uint32 Run() override;
private:
	struct FRecord { FString FileName, Text; int64 Bytes = 0; };
	FString Directory;
	TQueue<FRecord, EQueueMode::Mpsc> Queue;
	FEvent* Wake = nullptr;
	FRunnableThread* Thread = nullptr;
	std::atomic<int64> PendingBytes{0};
	std::atomic<bool> Finishing{false}, Finished{false};
	mutable FCriticalSection ErrorMutex;
	FString Error;
	void SetError(const FString& Value);
};
