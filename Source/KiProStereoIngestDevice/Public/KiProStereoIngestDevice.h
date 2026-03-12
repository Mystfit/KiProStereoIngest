// KiPro Stereo Video Ingest Plugin

#pragma once

#include "LiveLinkDevice.h"

#include "Ingest/LiveLinkDeviceCapability_Ingest.h"
#include "LiveLinkDeviceCapability_Connection.h"

#include "Misc/Optional.h"
#include "Async/TaskProgress.h"

#include "BaseIngestLiveLinkDevice.h"
#include "KiProRestClient.h"

#include "KiProStereoIngestDevice.generated.h"


UENUM(BlueprintType)
enum class EKiProSplitMode : uint8
{
	Anaglyph = 0		UMETA(DisplayName = "Anaglyph (Red/Cyan)"),
	SideBySide			UMETA(DisplayName = "Side-by-Side"),
	TopAndBottom		UMETA(DisplayName = "Top-and-Bottom")
};


UCLASS(BlueprintType)
class UKiProStereoIngestDeviceSettings : public ULiveLinkDeviceSettings
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "KiPro Stereo Ingest")
	FString DisplayName = TEXT("KiPro Stereo Ingest");

	/** IP address of the KiPro device (e.g. "192.168.1.100") */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "KiPro Stereo Ingest")
	FString KiProAddress;

	/** Stereo video format recorded by the KiPro */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "KiPro Stereo Ingest")
	EKiProSplitMode SplitMode = EKiProSplitMode::SideBySide;

	/** Local directory for downloaded clips and split output */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "KiPro Stereo Ingest")
	FDirectoryPath DownloadDirectory;
};


UCLASS(BlueprintType, meta = (DisplayName = "KiPro Stereo Video Ingest", ToolTip = "Download and split stereo video from AJA KiPro devices"))
class UKiProStereoIngestDevice final : public UBaseIngestLiveLinkDevice
	, public ILiveLinkDeviceCapability_Connection
{
	GENERATED_BODY()

public:
	UKiProStereoIngestDevice() = default;
	~UKiProStereoIngestDevice() = default;

	UFUNCTION(BlueprintCallable, Category = "KiPro Stereo Ingest")
	const UKiProStereoIngestDeviceSettings* GetSettings() const;

	//~ Begin ULiveLinkDevice interface
	virtual TSubclassOf<ULiveLinkDeviceSettings> GetSettingsClass() const override;
	virtual FText GetDisplayName() const override;
	virtual EDeviceHealth GetDeviceHealth() const override;
	virtual FText GetHealthText() const override;
	virtual void OnSettingChanged(const FPropertyChangedEvent& InPropertyChangedEvent) override;
	//~ End ULiveLinkDevice interface

private:

	virtual FString GetFullTakePath(UE::CaptureManager::FTakeId InTakeId) const override;

	//~ Begin ULiveLinkDeviceCapability_Ingest interface
	virtual void RunDownloadTake(const UIngestCapability_ProcessHandle* InProcessHandle,
								 const UIngestCapability_Options* InIngestOptions) override;
	virtual void RunConvertAndUploadTake(const UIngestCapability_ProcessHandle* InProcessHandle,
										 const UIngestCapability_Options* InIngestOptions) override;
	virtual void UpdateTakeList_Implementation(UIngestCapability_UpdateTakeListCallback* InCallback) override;
	//~ End ULiveLinkDeviceCapability_Ingest interface

	//~ Begin ILiveLinkDeviceCapability_Connection interface
	virtual ELiveLinkDeviceConnectionStatus GetConnectionStatus_Implementation() const override;
	virtual FString GetHardwareId_Implementation() const override;
	virtual bool SetHardwareId_Implementation(const FString& HardwareID) override;
	virtual bool Connect_Implementation() override;
	virtual bool Disconnect_Implementation() override;
	//~ End ILiveLinkDeviceCapability_Connection interface

	/** Convert EKiProSplitMode to CLI string for the anaglyph_splitter script */
	static FString SplitModeToString(EKiProSplitMode Mode);

	/** Convert EIngestCapability_ImageRotation to degrees for the anaglyph_splitter script */
	static int32 RotationToDegrees(EIngestCapability_ImageRotation Rotation);

	/** Get the path to the bundled anaglyph_splitter.py script */
	FString GetSplitterScriptPath() const;

	/** Run the anaglyph_splitter.py script on a downloaded video file */
	TValueOrError<void, FString> RunSplitter(
		const FString& InputVideoPath,
		const FString& OutputDir,
		EKiProSplitMode SplitMode,
		EIngestCapability_ImageRotation Rotation) const;

	/** KiPro REST client, created on connect */
	TUniquePtr<FKiProRestClient> KiProClient;

	/** Map from take ID to KiPro clip name */
	TMap<int32, FString> ClipNames;

	/** Map from take ID to local path where split output lives */
	TMap<int32, FString> FullTakePaths;
};
