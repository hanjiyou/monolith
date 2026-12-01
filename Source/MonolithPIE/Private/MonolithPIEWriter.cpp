#include "MonolithPIEWriter.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/RunnableThread.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

FMonolithPIEWriter::FMonolithPIEWriter(FString InDirectory) : Directory(MoveTemp(InDirectory))
{
	Wake = FPlatformProcess::GetSynchEventFromPool(false);
}

FMonolithPIEWriter::~FMonolithPIEWriter()
{
	RequestFinish();
	if (Thread) { Thread->WaitForCompletion(); delete Thread; }
	FPlatformProcess::ReturnSynchEventToPool(Wake);
}

bool FMonolithPIEWriter::Start()
{
	Thread = FRunnableThread::Create(this, TEXT("MonolithPIEWriter"), 0, TPri_BelowNormal);
	if (!Thread) { SetError(TEXT("writer_thread_creation_failed")); Finished.store(true); }
	return Thread != nullptr;
}

bool FMonolithPIEWriter::Enqueue(const FString& FileName, FString Text, bool bTerminal)
{
	// A terminal record has a small reserve so backpressure can still leave an honest summary.
	const int64 Bytes = int64(Text.Len()) * sizeof(TCHAR);
	const int64 Limit = 4 * 1024 * 1024 + (bTerminal ? 64 * 1024 : 0);
	if (Finishing.load() || Finished.load() || !GetError().IsEmpty() || PendingBytes.load() + Bytes > Limit) return false;
	PendingBytes.fetch_add(Bytes);
	Queue.Enqueue({FileName, MoveTemp(Text), Bytes});
	Wake->Trigger();
	return true;
}

void FMonolithPIEWriter::RequestFinish()
{
	Finishing.store(true);
	if (Wake) Wake->Trigger();
}

void FMonolithPIEWriter::SetError(const FString& Value)
{
	FScopeLock Lock(&ErrorMutex);
	if (Error.IsEmpty()) Error = Value;
}

FString FMonolithPIEWriter::GetError() const
{
	FScopeLock Lock(&ErrorMutex);
	return Error;
}

uint32 FMonolithPIEWriter::Run()
{
	// Filenames are fixed by the service, never supplied by MCP clients.
	TMap<FString, TUniquePtr<IFileHandle>> Handles;
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	for (;;)
	{
		FRecord Record;
		while (Queue.Dequeue(Record))
		{
			if (GetError().IsEmpty())
			{
				auto& Handle = Handles.FindOrAdd(Record.FileName);
				if (!Handle) Handle.Reset(PlatformFile.OpenWrite(*FPaths::Combine(Directory, Record.FileName), true, true));
				FTCHARToUTF8 Utf8(*Record.Text);
				if (!Handle || !Handle->Write(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length()))
					SetError(TEXT("evidence_write_failed"));
			}
			PendingBytes.fetch_sub(Record.Bytes);
		}
		if (Finishing.load()) break;
		Wake->Wait(100);
	}
	for (auto& Entry : Handles)
		if (Entry.Value && !Entry.Value->Flush()) SetError(TEXT("evidence_flush_failed"));
	Handles.Empty();
	Finished.store(true);
	return 0;
}
