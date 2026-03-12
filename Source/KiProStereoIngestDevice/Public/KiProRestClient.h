// KiPro Stereo Video Ingest Plugin

#pragma once

#include "CoreMinimal.h"
#include "Templates/ValueOrError.h"

/**
 * Playlist entry from KiPro device.
 */
struct FKiProClipInfo
{
	FString ClipName;
};

/**
 * C++ client for the AJA KiPro REST API.
 *
 * This is a synchronous client designed to run on worker threads (not the game thread).
 * Ported from the Python AJA REST library (aja.embedded.rest.kipro).
 *
 * REST endpoints used:
 *   GET /options?{param_id}                           - Get parameter value
 *   GET /config?action=set&paramid={id}&value={val}   - Set parameter value
 *   GET /clips?action=get_playlists                   - List playlists and clips
 *   GET /media/{clip_name}                            - Download clip file
 */
class FKiProRestClient
{
public:

	explicit FKiProRestClient(const FString& InBaseUrl);

	/** Test connectivity by retrieving firmware version. Returns version string on success. */
	TValueOrError<FString, FString> GetFirmwareVersion();

	/** Check if the device is reachable. */
	TValueOrError<bool, FString> IsAlive();

	/** Get a parameter value from the device. Returns (value_int, description_text). */
	TValueOrError<FString, FString> GetParameter(const FString& ParamId);

	/** Set a parameter on the device. */
	TValueOrError<void, FString> SetParameter(const FString& ParamId, int32 Value);

	/** Switch the KiPro to Data-LAN mode for file transfers. */
	TValueOrError<void, FString> SetMediaStateDataLAN();

	/** Switch the KiPro back to Record-Play mode. */
	TValueOrError<void, FString> SetMediaStateRecordPlay();

	/** Get all playlists from the KiPro. Each playlist contains clip names. */
	TValueOrError<TArray<TArray<FKiProClipInfo>>, FString> GetPlaylists();

	/** Get the name of the currently selected clip. */
	TValueOrError<FString, FString> GetCurrentClipName();

	/**
	 * Download a clip from the KiPro device to a local file.
	 * Streams the file to disk to handle large video files.
	 *
	 * @param ClipName   Name of the clip on the KiPro (e.g. "MySlate_T001.mov")
	 * @param OutputPath Full local path where the file will be saved
	 * @param ProgressCallback Optional callback with (BytesReceived, TotalBytes)
	 * @return Success or error message
	 */
	TValueOrError<void, FString> DownloadClip(
		const FString& ClipName,
		const FString& OutputPath,
		TFunction<void(int64, int64)> ProgressCallback = nullptr);

private:

	/** Perform a synchronous HTTP GET request. Returns (StatusCode, ResponseBody). */
	TPair<int32, FString> HttpGet(const FString& Url, float TimeoutSeconds = 5.0f);

	/**
	 * Perform a synchronous HTTP GET and stream the response body to a file.
	 * Used for large file downloads.
	 */
	TValueOrError<void, FString> HttpGetToFile(
		const FString& Url,
		const FString& OutputPath,
		TFunction<void(int64, int64)> ProgressCallback = nullptr,
		float TimeoutSeconds = 600.0f);

	/**
	 * Parse a KiPro JSON response and extract the "selected" option's text value.
	 * KiPro returns an array of option objects, with the active one marked as selected.
	 */
	TOptional<FString> GetSelectedText(const FString& JsonResponse);

	/** The base URL for the KiPro device (e.g., "http://192.168.1.100") */
	FString BaseUrl;
};

/**
 * RAII scope guard for KiPro media state.
 * Ensures the KiPro is returned to Record-Play mode when the scope exits.
 */
class FKiProMediaStateGuard
{
public:
	explicit FKiProMediaStateGuard(FKiProRestClient& InClient)
		: Client(InClient)
	{
	}

	~FKiProMediaStateGuard()
	{
		Client.SetMediaStateRecordPlay();
	}

private:
	FKiProRestClient& Client;
};
