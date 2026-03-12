// KiPro Stereo Video Ingest Plugin

#include "KiProStereoIngestDevice.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Settings/CaptureManagerSettings.h"
#include "CaptureManagerMediaRWModule.h"
#include "Asset/CaptureAssetSanitization.h"
#include "Interfaces/IPluginManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogKiProStereoIngest, Log, All);
#define LOCTEXT_NAMESPACE "KiProStereoIngestDevice"

const UKiProStereoIngestDeviceSettings* UKiProStereoIngestDevice::GetSettings() const
{
	return GetDeviceSettings<UKiProStereoIngestDeviceSettings>();
}

TSubclassOf<ULiveLinkDeviceSettings> UKiProStereoIngestDevice::GetSettingsClass() const
{
	return UKiProStereoIngestDeviceSettings::StaticClass();
}

FText UKiProStereoIngestDevice::GetDisplayName() const
{
	return FText::FromString(GetSettings()->DisplayName);
}

EDeviceHealth UKiProStereoIngestDevice::GetDeviceHealth() const
{
	return EDeviceHealth::Nominal;
}

FText UKiProStereoIngestDevice::GetHealthText() const
{
	return FText::FromString(TEXT("Nominal"));
}

void UKiProStereoIngestDevice::OnSettingChanged(const FPropertyChangedEvent& InPropertyChangedEvent)
{
	Super::OnSettingChanged(InPropertyChangedEvent);

	const FName& PropertyName = InPropertyChangedEvent.GetMemberPropertyName();

	if (GET_MEMBER_NAME_CHECKED(UKiProStereoIngestDeviceSettings, KiProAddress) == PropertyName)
	{
		// Reconnect when address changes
		Disconnect_Implementation();

		if (!GetSettings()->KiProAddress.IsEmpty())
		{
			Connect_Implementation();
		}
	}
}

// ============================================================================
// Connection Capability
// ============================================================================

ELiveLinkDeviceConnectionStatus UKiProStereoIngestDevice::GetConnectionStatus_Implementation() const
{
	if (KiProClient.IsValid())
	{
		return ELiveLinkDeviceConnectionStatus::Connected;
	}
	return ELiveLinkDeviceConnectionStatus::Disconnected;
}

FString UKiProStereoIngestDevice::GetHardwareId_Implementation() const
{
	return GetSettings()->KiProAddress;
}

bool UKiProStereoIngestDevice::SetHardwareId_Implementation(const FString& HardwareID)
{
	return false;
}

bool UKiProStereoIngestDevice::Connect_Implementation()
{
	const UKiProStereoIngestDeviceSettings* DeviceSettings = GetSettings();

	if (DeviceSettings->KiProAddress.IsEmpty())
	{
		UE_LOG(LogKiProStereoIngest, Warning, TEXT("KiPro address is empty, cannot connect"));
		return false;
	}

	FString BaseUrl = FString::Printf(TEXT("http://%s"), *DeviceSettings->KiProAddress);
	KiProClient = MakeUnique<FKiProRestClient>(BaseUrl);

	// Network reachability is verified lazily on the worker thread when UpdateTakeList runs.
	// We set Connected here optimistically, matching the pattern of other local-source ingest devices.
	SetConnectionStatus(ELiveLinkDeviceConnectionStatus::Connected);

	UE_LOG(LogKiProStereoIngest, Display, TEXT("KiPro client created for %s"), *DeviceSettings->KiProAddress);
	return true;
}

bool UKiProStereoIngestDevice::Disconnect_Implementation()
{
	KiProClient.Reset();
	SetConnectionStatus(ELiveLinkDeviceConnectionStatus::Disconnected);
	return true;
}

// ============================================================================
// Take Discovery
// ============================================================================

void UKiProStereoIngestDevice::UpdateTakeList_Implementation(UIngestCapability_UpdateTakeListCallback* InCallback)
{
	AsyncTask(ENamedThreads::AnyThread, [this, Callback = TStrongObjectPtr<UIngestCapability_UpdateTakeListCallback>(InCallback)]()
	{
		RemoveAllTakes();
		ClipNames.Empty();
		FullTakePaths.Empty();

		if (!KiProClient.IsValid())
		{
			UE_LOG(LogKiProStereoIngest, Warning, TEXT("Not connected to KiPro, cannot update take list"));
			ExecuteUpdateTakeListCallback(Callback.Get(), Execute_GetTakeIdentifiers(this));
			return;
		}

		// Switch to Data-LAN mode to access clips
		auto MediaStateResult = KiProClient->SetMediaStateDataLAN();
		if (MediaStateResult.HasError())
		{
			UE_LOG(LogKiProStereoIngest, Warning, TEXT("Failed to switch KiPro to Data-LAN mode: %s"), *MediaStateResult.GetError());
			ExecuteUpdateTakeListCallback(Callback.Get(), Execute_GetTakeIdentifiers(this));
			return;
		}

		// Ensure we switch back to Record-Play when done
		FKiProMediaStateGuard MediaStateGuard(*KiProClient);

		// Get playlists
		auto PlaylistsResult = KiProClient->GetPlaylists();
		if (PlaylistsResult.HasError())
		{
			UE_LOG(LogKiProStereoIngest, Warning, TEXT("Failed to get playlists from KiPro: %s"), *PlaylistsResult.GetError());
			ExecuteUpdateTakeListCallback(Callback.Get(), Execute_GetTakeIdentifiers(this));
			return;
		}

		const TArray<TArray<FKiProClipInfo>>& AllPlaylists = PlaylistsResult.GetValue();

		int32 TakeIndex = 1;
		for (const TArray<FKiProClipInfo>& Playlist : AllPlaylists)
		{
			for (const FKiProClipInfo& ClipInfo : Playlist)
			{
				FTakeMetadata TakeMetadata;
				TakeMetadata.Version.Major = 4;
				TakeMetadata.Version.Minor = 1;

				// Use clip name (without extension) as slate
				FString ClipStem = FPaths::GetBaseFilename(ClipInfo.ClipName);
				TakeMetadata.Slate = ClipStem;
				TakeMetadata.TakeNumber = TakeIndex;
				TakeMetadata.UniqueId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
				TakeMetadata.DateTime = FDateTime::Now();
				TakeMetadata.Device.Model = TEXT("KiPro");

				// Create placeholder video entries (2 videos for stereo)
				// Actual video info will be populated after download+split
				FTakeMetadata::FVideo VideoTop;
				VideoTop.Name = TEXT("top");
				TakeMetadata.Video.Add(MoveTemp(VideoTop));

				FTakeMetadata::FVideo VideoBottom;
				VideoBottom.Name = TEXT("bottom");
				TakeMetadata.Video.Add(MoveTemp(VideoBottom));

				int32 TakeId = AddTake(MoveTemp(TakeMetadata));
				ClipNames.Add(TakeId, ClipInfo.ClipName);

				PublishEvent<FIngestCapability_TakeAddedEvent>(TakeId);

				UE_LOG(LogKiProStereoIngest, Display, TEXT("Found clip: %s (TakeId=%d)"), *ClipInfo.ClipName, TakeId);

				TakeIndex++;
			}
		}

		UE_LOG(LogKiProStereoIngest, Display, TEXT("Found %d clips on KiPro"), TakeIndex - 1);

		ExecuteUpdateTakeListCallback(Callback.Get(), Execute_GetTakeIdentifiers(this));
	});
}

// ============================================================================
// Download + Split
// ============================================================================

FString UKiProStereoIngestDevice::GetFullTakePath(UE::CaptureManager::FTakeId InTakeId) const
{
	if (const FString* TakePath = FullTakePaths.Find(InTakeId))
	{
		return *TakePath;
	}
	return FString();
}

void UKiProStereoIngestDevice::RunDownloadTake(
	const UIngestCapability_ProcessHandle* InProcessHandle,
	const UIngestCapability_Options* InIngestOptions)
{
	AsyncTask(ENamedThreads::AnyThread, [this,
		ProcessHandle = TStrongObjectPtr<const UIngestCapability_ProcessHandle>(InProcessHandle),
		IngestOptions = TStrongObjectPtr<const UIngestCapability_Options>(InIngestOptions)]()
	{
		const int32 TakeId = ProcessHandle->GetTakeId();
		const FString* ClipNamePtr = ClipNames.Find(TakeId);

		if (ClipNamePtr == nullptr)
		{
			ExecuteProcessFinishedReporter(ProcessHandle.Get(),
				MakeError(FIngestCapability_Error::InvalidArgument,
					FString::Printf(TEXT("No clip name found for take ID %d"), TakeId)));
			return;
		}

		const FString& ClipName = *ClipNamePtr;
		const FString ClipStem = FPaths::GetBaseFilename(ClipName);
		const UKiProStereoIngestDeviceSettings* DeviceSettings = GetSettings();

		if (!KiProClient.IsValid())
		{
			ExecuteProcessFinishedReporter(ProcessHandle.Get(),
				MakeError(FIngestCapability_Error::InternalError, TEXT("Not connected to KiPro")));
			return;
		}

		FString DownloadDir = DeviceSettings->DownloadDirectory.Path;
		if (DownloadDir.IsEmpty())
		{
			DownloadDir = FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("KiProStereoIngest"));
		}

		// Step 1: Switch to Data-LAN mode
		auto MediaStateResult = KiProClient->SetMediaStateDataLAN();
		if (MediaStateResult.HasError())
		{
			ExecuteProcessFinishedReporter(ProcessHandle.Get(),
				MakeError(FIngestCapability_Error::InternalError,
					FString::Printf(TEXT("Failed to switch to Data-LAN mode: %s"), *MediaStateResult.GetError())));
			return;
		}

		FKiProMediaStateGuard MediaStateGuard(*KiProClient);

		// Step 2: Download the clip
		FString DownloadPath = FPaths::Combine(DownloadDir, ClipName);
		UE_LOG(LogKiProStereoIngest, Display, TEXT("Downloading clip '%s' to '%s'"), *ClipName, *DownloadPath);

		ExecuteProcessProgressReporter(ProcessHandle.Get(), 0.05);

		auto DownloadResult = KiProClient->DownloadClip(ClipName, DownloadPath,
			[this, &ProcessHandle](int64 BytesReceived, int64 TotalBytes)
			{
				if (TotalBytes > 0)
				{
					double Progress = 0.05 + 0.45 * (static_cast<double>(BytesReceived) / static_cast<double>(TotalBytes));
					ExecuteProcessProgressReporter(ProcessHandle.Get(), Progress);
				}
			});

		if (DownloadResult.HasError())
		{
			ExecuteProcessFinishedReporter(ProcessHandle.Get(),
				MakeError(FIngestCapability_Error::InternalError,
					FString::Printf(TEXT("Download failed: %s"), *DownloadResult.GetError())));
			return;
		}

		ExecuteProcessProgressReporter(ProcessHandle.Get(), 0.5);

		// Step 3: Run the anaglyph splitter
		FString SplitOutputDir = FPaths::Combine(DownloadDir, ClipStem);

		UE_LOG(LogKiProStereoIngest, Display, TEXT("Splitting '%s' with mode '%s' to '%s'"),
			*DownloadPath,
			*SplitModeToString(DeviceSettings->SplitMode),
			*SplitOutputDir);

		auto SplitResult = RunSplitter(
			DownloadPath,
			SplitOutputDir,
			DeviceSettings->SplitMode,
			IngestOptions->Video.Rotation);

		if (SplitResult.HasError())
		{
			ExecuteProcessFinishedReporter(ProcessHandle.Get(),
				MakeError(FIngestCapability_Error::InternalError,
					FString::Printf(TEXT("Splitting failed: %s"), *SplitResult.GetError())));
			return;
		}

		// Step 4: Store the split output path for GetFullTakePath
		FullTakePaths.Add(TakeId, SplitOutputDir);

		// Step 5: Update take metadata with actual file paths so the ingest pipeline
		// can find the video files (PathType::File) rather than treating paths as image sequence folders.
		{
			TOptional<FTakeMetadata> MaybeTakeMetadata = GetTakeMetadata(TakeId);
			if (MaybeTakeMetadata.IsSet())
			{
				FTakeMetadata UpdatedMetadata = MaybeTakeMetadata.GetValue();
				const FString VideoExtension = FPaths::GetExtension(ClipName);  // e.g., "mov"

				UpdatedMetadata.Video.Empty();

				FTakeMetadata::FVideo VideoTop;
				VideoTop.Name = TEXT("top");
				VideoTop.Path = FString::Printf(TEXT("top.%s"), *VideoExtension);
				VideoTop.PathType = FTakeMetadata::FVideo::EPathType::File;
				VideoTop.Format = VideoExtension;
				UpdatedMetadata.Video.Add(MoveTemp(VideoTop));

				FTakeMetadata::FVideo VideoBottom;
				VideoBottom.Name = TEXT("bottom");
				VideoBottom.Path = FString::Printf(TEXT("bottom.%s"), *VideoExtension);
				VideoBottom.PathType = FTakeMetadata::FVideo::EPathType::File;
				VideoBottom.Format = VideoExtension;
				UpdatedMetadata.Video.Add(MoveTemp(VideoBottom));

				UpdatedMetadata.Audio.Empty();

				// Discover all wav files in the split output directory and add as audio tracks
				UE_LOG(LogKiProStereoIngest, Display, TEXT("Scanning for audio files in: '%s'"), *SplitOutputDir);
				int32 AudioCounter = 1;
				IFileManager::Get().IterateDirectory(*SplitOutputDir, [&](const TCHAR* InPath, bool bIsDirectory) -> bool
				{
					UE_LOG(LogKiProStereoIngest, Display, TEXT("  Found entry: '%s' (isDir=%d)"), InPath, bIsDirectory);
					if (!bIsDirectory && FPaths::GetExtension(InPath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
					{
						FTakeMetadata::FAudio AudioEntry;
						AudioEntry.Name = FString::Printf(TEXT("audio%d"), AudioCounter++);
						AudioEntry.Path = FPaths::GetCleanFilename(InPath);
						UE_LOG(LogKiProStereoIngest, Display, TEXT("  Adding audio track: Name='%s', Path='%s'"), *AudioEntry.Name, *AudioEntry.Path);
						UpdatedMetadata.Audio.Add(MoveTemp(AudioEntry));
					}
					return true;
				});
				UE_LOG(LogKiProStereoIngest, Display, TEXT("Total audio tracks added: %d"), AudioCounter - 1);

				UpdateTake(TakeId, MoveTemp(UpdatedMetadata));
			}
		}

		ExecuteProcessProgressReporter(ProcessHandle.Get(), 1.0);
		ExecuteProcessFinishedReporter(ProcessHandle.Get(), MakeValue());
	});
}

// ============================================================================
// Convert + Upload
// ============================================================================

void UKiProStereoIngestDevice::RunConvertAndUploadTake(
	const UIngestCapability_ProcessHandle* InProcessHandle,
	const UIngestCapability_Options* InIngestOptions)
{
	AsyncTask(ENamedThreads::AnyThread, [this,
		ProcessHandle = TStrongObjectPtr<const UIngestCapability_ProcessHandle>(InProcessHandle),
		IngestOptions = TStrongObjectPtr<const UIngestCapability_Options>(InIngestOptions)]()
	{
		static constexpr uint32 NumberOfTasks = 2;

		using namespace UE::CaptureManager;
		TSharedPtr<FTaskProgress> TaskProgress
			= MakeShared<FTaskProgress>(NumberOfTasks, FTaskProgress::FProgressReporter::CreateLambda(
				[this, ProcessHandle](double InProgress)
				{
					ExecuteProcessProgressReporter(ProcessHandle.Get(), InProgress);
				}));

		// Clear rotation since the splitter already applied it during download
		// We create a mutable copy of the options to avoid double-rotation
		UIngestCapability_Options* MutableOptions = NewObject<UIngestCapability_Options>();
		MutableOptions->WorkingDirectory = IngestOptions->WorkingDirectory;
		MutableOptions->DownloadDirectory = IngestOptions->DownloadDirectory;
		MutableOptions->Video = IngestOptions->Video;
		MutableOptions->Video.Rotation = EIngestCapability_ImageRotation::None;
		MutableOptions->Audio = IngestOptions->Audio;
		MutableOptions->UploadHostName = IngestOptions->UploadHostName;

		// Log take metadata for debugging
		int32 TakeId = ProcessHandle->GetTakeId();
		FString TakeFullPath = GetFullTakePath(TakeId);
		UE_LOG(LogKiProStereoIngest, Display, TEXT("ConvertAndUpload: TakeId=%d, TakeOriginDirectory='%s'"), TakeId, *TakeFullPath);

		TOptional<FTakeMetadata> MaybeTakeMetadata = GetTakeMetadata(TakeId);
		if (MaybeTakeMetadata.IsSet())
		{
			const FTakeMetadata& Meta = MaybeTakeMetadata.GetValue();
			UE_LOG(LogKiProStereoIngest, Display, TEXT("ConvertAndUpload: %d video entries, %d audio entries"), Meta.Video.Num(), Meta.Audio.Num());
			for (int32 i = 0; i < Meta.Audio.Num(); ++i)
			{
				FString FullAudioPath = FPaths::ConvertRelativePathToFull(TakeFullPath, Meta.Audio[i].Path);
				UE_LOG(LogKiProStereoIngest, Display, TEXT("  Audio[%d]: Name='%s', Path='%s', FullPath='%s', Exists=%s"),
					i, *Meta.Audio[i].Name, *Meta.Audio[i].Path, *FullAudioPath,
					FPaths::FileExists(FullAudioPath) ? TEXT("YES") : TEXT("NO"));
			}
		}
		else
		{
			UE_LOG(LogKiProStereoIngest, Warning, TEXT("ConvertAndUpload: No take metadata found for TakeId=%d"), TakeId);
		}

		Super::IngestTake(ProcessHandle.Get(), MutableOptions, MoveTemp(TaskProgress));
	});
}

// ============================================================================
// Splitter Integration
// ============================================================================

FString UKiProStereoIngestDevice::SplitModeToString(EKiProSplitMode Mode)
{
	switch (Mode)
	{
	case EKiProSplitMode::Anaglyph:     return TEXT("anaglyph");
	case EKiProSplitMode::SideBySide:   return TEXT("sbs");
	case EKiProSplitMode::TopAndBottom: return TEXT("tab");
	default:                             return TEXT("sbs");
	}
}

int32 UKiProStereoIngestDevice::RotationToDegrees(EIngestCapability_ImageRotation Rotation)
{
	switch (Rotation)
	{
	case EIngestCapability_ImageRotation::CW_90:  return 90;
	case EIngestCapability_ImageRotation::CW_180: return 180;
	case EIngestCapability_ImageRotation::CW_270: return 270;
	default:                                       return 0;
	}
}

FString UKiProStereoIngestDevice::GetSplitterScriptPath() const
{
	// The script is bundled in the plugin's Content/Python/kipro/ directory
	TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("KiProStereoIngest"));
	if (Plugin.IsValid())
	{
		FString PluginContentDir = Plugin->GetContentDir();
		return FPaths::Combine(PluginContentDir, TEXT("Python"), TEXT("kipro"), TEXT("anaglyph_splitter.py"));
	}

	// Fallback: try relative to the module
	FString ModuleDir = FPaths::GetPath(FModuleManager::Get().GetModuleFilename(TEXT("KiProStereoIngestDevice")));
	return FPaths::Combine(ModuleDir, TEXT(".."), TEXT(".."), TEXT("Content"), TEXT("Python"), TEXT("kipro"), TEXT("anaglyph_splitter.py"));
}

TValueOrError<void, FString> UKiProStereoIngestDevice::RunSplitter(
	const FString& InputVideoPath,
	const FString& OutputDir,
	EKiProSplitMode SplitMode,
	EIngestCapability_ImageRotation Rotation) const
{
	check(!IsInGameThread());

	FString ScriptPath = GetSplitterScriptPath();
	if (!FPaths::FileExists(ScriptPath))
	{
		return MakeError(FString::Printf(TEXT("Splitter script not found at: %s"), *ScriptPath));
	}

	// Build the command line arguments for the splitter script
	FString ModeStr = SplitModeToString(SplitMode);
	FString Args = FString::Printf(TEXT("\"%s\" --mode %s --output \"%s\""),
		*InputVideoPath, *ModeStr, *OutputDir);

	int32 RotationDegrees = RotationToDegrees(Rotation);
	if (RotationDegrees > 0)
	{
		Args += FString::Printf(TEXT(" --rotate %d"), RotationDegrees);
	}

	// Use Unreal's Python executable
	FString PythonExecutable = FPaths::Combine(
		FPaths::EngineDir(), TEXT("Binaries"), TEXT("ThirdParty"), TEXT("Python3"),
		FPlatformProcess::GetBinariesSubdirectory(), TEXT("python3"));

#if PLATFORM_WINDOWS
	PythonExecutable += TEXT(".exe");
#endif

	if (!FPaths::FileExists(PythonExecutable))
	{
		// Fallback to system Python
		PythonExecutable = TEXT("python");
	}

	FString FullArgs = FString::Printf(TEXT("\"%s\" %s"), *ScriptPath, *Args);

	UE_LOG(LogKiProStereoIngest, Display, TEXT("Running splitter: %s %s"), *PythonExecutable, *FullArgs);

	int32 ReturnCode = -1;
	FString StdOut;
	FString StdErr;

	FPlatformProcess::ExecProcess(*PythonExecutable, *FullArgs, &ReturnCode, &StdOut, &StdErr);

	if (!StdOut.IsEmpty())
	{
		UE_LOG(LogKiProStereoIngest, Display, TEXT("Splitter stdout:\n%s"), *StdOut);
	}

	if (ReturnCode != 0)
	{
		FString ErrorMsg = StdErr.IsEmpty() ? FString::Printf(TEXT("Splitter exited with code %d"), ReturnCode) : StdErr;
		UE_LOG(LogKiProStereoIngest, Error, TEXT("Splitter failed: %s"), *ErrorMsg);
		return MakeError(MoveTemp(ErrorMsg));
	}

	// Verify output files exist (top and bottom videos)
	bool bFoundTop = false;
	bool bFoundBottom = false;

	IFileManager::Get().IterateDirectory(*OutputDir, [&](const TCHAR* InPath, bool bInIsDirectory)
	{
		if (!bInIsDirectory)
		{
			FString FileName = FPaths::GetBaseFilename(InPath);
			if (FileName == TEXT("top"))
			{
				bFoundTop = true;
			}
			else if (FileName == TEXT("bottom"))
			{
				bFoundBottom = true;
			}
		}
		return true;
	});

	if (!bFoundTop || !bFoundBottom)
	{
		return MakeError(FString::Printf(TEXT("Splitter output incomplete: top=%s bottom=%s in %s"),
			bFoundTop ? TEXT("found") : TEXT("MISSING"),
			bFoundBottom ? TEXT("found") : TEXT("MISSING"),
			*OutputDir));
	}

	UE_LOG(LogKiProStereoIngest, Display, TEXT("Splitter completed successfully. Output in: %s"), *OutputDir);
	return MakeValue();
}

#undef LOCTEXT_NAMESPACE
