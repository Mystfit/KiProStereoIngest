// KiPro Stereo Video Ingest Plugin

#include "KiProRestClient.h"

#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "HAL/Event.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GenericPlatform/GenericPlatformHttp.h"

DEFINE_LOG_CATEGORY_STATIC(LogKiProRestClient, Log, All);

FKiProRestClient::FKiProRestClient(const FString& InBaseUrl)
	: BaseUrl(InBaseUrl)
{
	// Ensure no trailing slash
	if (BaseUrl.EndsWith(TEXT("/")))
	{
		BaseUrl.LeftChopInline(1);
	}
}

TPair<int32, FString> FKiProRestClient::HttpGet(const FString& Url, float TimeoutSeconds)
{
	check(!IsInGameThread());
	check(!IsInGameThread());

	FHttpModule& HttpModule = FHttpModule::Get();
	TSharedRef<IHttpRequest> Request = HttpModule.CreateRequest();

	Request->SetURL(Url);
	Request->SetVerb(TEXT("GET"));
	Request->SetTimeout(TimeoutSeconds);

	FEvent* CompletionEvent = FPlatformProcess::GetSynchEventFromPool(true);

	int32 ResponseCode = 0;
	FString ResponseBody;

	Request->OnProcessRequestComplete().BindLambda(
		[&ResponseCode, &ResponseBody, CompletionEvent](FHttpRequestPtr InRequest, FHttpResponsePtr InResponse, bool bSuccess)
		{
			if (bSuccess && InResponse.IsValid())
			{
				ResponseCode = InResponse->GetResponseCode();
				ResponseBody = InResponse->GetContentAsString();
			}
			CompletionEvent->Trigger();
		});

	Request->ProcessRequest();
	CompletionEvent->Wait();
	FPlatformProcess::ReturnSynchEventToPool(CompletionEvent);

	return TPair<int32, FString>(ResponseCode, MoveTemp(ResponseBody));
}

TValueOrError<void, FString> FKiProRestClient::HttpGetToFile(
	const FString& Url,
	const FString& OutputPath,
	TFunction<void(int64, int64)> ProgressCallback,
	float TimeoutSeconds)
{
	check(!IsInGameThread());

	FHttpModule& HttpModule = FHttpModule::Get();
	TSharedRef<IHttpRequest> Request = HttpModule.CreateRequest();

	Request->SetURL(Url);
	Request->SetVerb(TEXT("GET"));
	Request->SetTimeout(TimeoutSeconds);

	FEvent* CompletionEvent = FPlatformProcess::GetSynchEventFromPool(true);

	int32 ResponseCode = 0;
	FString ErrorMessage;

	Request->OnProcessRequestComplete().BindLambda(
		[&ResponseCode, &ErrorMessage, &OutputPath, CompletionEvent](FHttpRequestPtr InRequest, FHttpResponsePtr InResponse, bool bSuccess)
		{
			if (bSuccess && InResponse.IsValid())
			{
				ResponseCode = InResponse->GetResponseCode();
				if (ResponseCode == 200)
				{
					const TArray<uint8>& Content = InResponse->GetContent();
					if (!FFileHelper::SaveArrayToFile(Content, *OutputPath))
					{
						ErrorMessage = FString::Printf(TEXT("Failed to save downloaded file to: %s"), *OutputPath);
					}
				}
				else
				{
					ErrorMessage = FString::Printf(TEXT("HTTP %d downloading clip from %s"), ResponseCode, *InRequest->GetURL());
				}
			}
			else
			{
				ErrorMessage = FString::Printf(TEXT("HTTP request failed for %s"), *InRequest->GetURL());
			}
			CompletionEvent->Trigger();
		});

	if (ProgressCallback)
	{
		Request->OnRequestProgress64().BindLambda(
			[&ProgressCallback](FHttpRequestPtr InRequest, uint64 BytesSent, uint64 BytesReceived)
			{
				// Content-Length may not always be available, pass 0 for total in that case
				int64 TotalSize = 0;
				if (InRequest->GetResponse().IsValid())
				{
					FString ContentLength = InRequest->GetResponse()->GetHeader(TEXT("Content-Length"));
					if (!ContentLength.IsEmpty())
					{
						TotalSize = FCString::Atoi64(*ContentLength);
					}
				}
				ProgressCallback(static_cast<int64>(BytesReceived), TotalSize);
			});
	}

	Request->ProcessRequest();
	CompletionEvent->Wait();
	FPlatformProcess::ReturnSynchEventToPool(CompletionEvent);

	if (!ErrorMessage.IsEmpty())
	{
		return MakeError(MoveTemp(ErrorMessage));
	}

	return MakeValue();
}

TOptional<FString> FKiProRestClient::GetSelectedText(const FString& JsonResponse)
{
	// KiPro returns JSON arrays like:
	// [{"value":"0","text":"Record-Play","selected":"true"}, {"value":"1","text":"Data - LAN"}]
	// We need to find the entry with "selected":"true" and return its "text".

	TArray<TSharedPtr<FJsonValue>> JsonArray;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonResponse);

	if (!FJsonSerializer::Deserialize(Reader, JsonArray))
	{
		UE_LOG(LogKiProRestClient, Warning, TEXT("Failed to parse KiPro JSON response: %s"), *JsonResponse);
		return {};
	}

	for (const TSharedPtr<FJsonValue>& Entry : JsonArray)
	{
		const TSharedPtr<FJsonObject>* ObjectPtr = nullptr;
		if (Entry->TryGetObject(ObjectPtr) && ObjectPtr != nullptr)
		{
			FString SelectedStr;
			if ((*ObjectPtr)->TryGetStringField(TEXT("selected"), SelectedStr) && SelectedStr == TEXT("true"))
			{
				FString TextStr;
				if ((*ObjectPtr)->TryGetStringField(TEXT("text"), TextStr))
				{
					return TextStr;
				}
			}
		}
	}

	return {};
}

TValueOrError<FString, FString> FKiProRestClient::GetFirmwareVersion()
{
	auto Result = GetParameter(TEXT("eParamID_SWVersion"));
	if (Result.HasError())
	{
		return MakeError(Result.StealError());
	}

	// The firmware version is returned as an integer that encodes 4 octets
	FString VersionStr = Result.GetValue();
	int64 VersionInt = FCString::Atoi64(*VersionStr);

	if (VersionInt == 0)
	{
		// It may already be a readable version string
		return MakeValue(MoveTemp(VersionStr));
	}

	// Decode version: 4 octets packed into a 32-bit integer
	FString DecodedVersion = FString::Printf(TEXT("%d.%d.%d.%d"),
		(VersionInt >> 24) & 0xFF,
		(VersionInt >> 16) & 0xFF,
		(VersionInt >> 8) & 0xFF,
		VersionInt & 0xFF);

	return MakeValue(MoveTemp(DecodedVersion));
}

TValueOrError<bool, FString> FKiProRestClient::IsAlive()
{
	auto Result = GetParameter(TEXT("eParamID_SWVersion"));
	if (Result.HasError())
	{
		return MakeValue(false);
	}
	return MakeValue(true);
}

TValueOrError<FString, FString> FKiProRestClient::GetParameter(const FString& ParamId)
{
	FString Url = BaseUrl + TEXT("/options?") + ParamId;

	auto [StatusCode, ResponseBody] = HttpGet(Url);

	if (StatusCode != 200)
	{
		return MakeError(FString::Printf(TEXT("HTTP %d getting parameter %s"), StatusCode, *ParamId));
	}

	TOptional<FString> SelectedText = GetSelectedText(ResponseBody);
	if (!SelectedText.IsSet())
	{
		return MakeError(FString::Printf(TEXT("Failed to parse selected value for parameter %s"), *ParamId));
	}

	return MakeValue(SelectedText.GetValue());
}

TValueOrError<void, FString> FKiProRestClient::SetParameter(const FString& ParamId, int32 Value)
{
	FString Url = FString::Printf(TEXT("%s/config?action=set&paramid=%s&value=%d"),
		*BaseUrl, *ParamId, Value);

	auto [StatusCode, ResponseBody] = HttpGet(Url);

	if (StatusCode != 200)
	{
		return MakeError(FString::Printf(TEXT("HTTP %d setting parameter %s to %d"), StatusCode, *ParamId, Value));
	}

	return MakeValue();
}

TValueOrError<void, FString> FKiProRestClient::SetMediaStateDataLAN()
{
	UE_LOG(LogKiProRestClient, Display, TEXT("Switching KiPro to Data-LAN mode"));
	return SetParameter(TEXT("eParamID_MediaState"), 1);
}

TValueOrError<void, FString> FKiProRestClient::SetMediaStateRecordPlay()
{
	UE_LOG(LogKiProRestClient, Display, TEXT("Switching KiPro to Record-Play mode"));
	return SetParameter(TEXT("eParamID_MediaState"), 0);
}

TValueOrError<TArray<TArray<FKiProClipInfo>>, FString> FKiProRestClient::GetPlaylists()
{
	FString Url = BaseUrl + TEXT("/clips?action=get_playlists");

	auto [StatusCode, ResponseBody] = HttpGet(Url, 10.0f);

	if (StatusCode != 200)
	{
		return MakeError(FString::Printf(TEXT("HTTP %d getting playlists"), StatusCode));
	}

	// Parse the playlists JSON response
	// Format: {"playlists": [{"playlist": [{"clipname": "clip1.mov"}, ...]}, ...]}
	TSharedPtr<FJsonObject> RootObject;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ResponseBody);

	if (!FJsonSerializer::Deserialize(Reader, RootObject) || !RootObject.IsValid())
	{
		return MakeError(TEXT("Failed to parse playlists JSON response"));
	}

	const TArray<TSharedPtr<FJsonValue>>* PlaylistsArray = nullptr;
	if (!RootObject->TryGetArrayField(TEXT("playlists"), PlaylistsArray))
	{
		return MakeError(TEXT("No 'playlists' field in response"));
	}

	TArray<TArray<FKiProClipInfo>> AllPlaylists;

	for (const TSharedPtr<FJsonValue>& PlaylistValue : *PlaylistsArray)
	{
		const TSharedPtr<FJsonObject>* PlaylistWrapperPtr = nullptr;
		if (!PlaylistValue->TryGetObject(PlaylistWrapperPtr) || PlaylistWrapperPtr == nullptr)
		{
			continue;
		}

		// "playlist" is an object with "name" and "cliplist" fields
		const TSharedPtr<FJsonObject>* PlaylistObjectPtr = nullptr;
		if (!(*PlaylistWrapperPtr)->TryGetObjectField(TEXT("playlist"), PlaylistObjectPtr) || PlaylistObjectPtr == nullptr)
		{
			continue;
		}

		const TArray<TSharedPtr<FJsonValue>>* ClipsArray = nullptr;
		if (!(*PlaylistObjectPtr)->TryGetArrayField(TEXT("cliplist"), ClipsArray))
		{
			continue;
		}

		TArray<FKiProClipInfo> Clips;

		for (const TSharedPtr<FJsonValue>& ClipValue : *ClipsArray)
		{
			FString ClipName;
			if (ClipValue->TryGetString(ClipName))
			{
				FKiProClipInfo Info;
				Info.ClipName = MoveTemp(ClipName);
				Clips.Add(MoveTemp(Info));
			}
		}

		AllPlaylists.Add(MoveTemp(Clips));
	}

	return MakeValue(MoveTemp(AllPlaylists));
}

TValueOrError<FString, FString> FKiProRestClient::GetCurrentClipName()
{
	return GetParameter(TEXT("eParamID_CurrentClip"));
}

TValueOrError<void, FString> FKiProRestClient::DownloadClip(
	const FString& ClipName,
	const FString& OutputPath,
	TFunction<void(int64, int64)> ProgressCallback)
{
	// Ensure output directory exists
	FString OutputDir = FPaths::GetPath(OutputPath);
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	if (!PlatformFile.CreateDirectoryTree(*OutputDir))
	{
		return MakeError(FString::Printf(TEXT("Failed to create output directory: %s"), *OutputDir));
	}

	FString DownloadUrl = BaseUrl + TEXT("/media/") + FGenericPlatformHttp::UrlEncode(ClipName);

	UE_LOG(LogKiProRestClient, Display, TEXT("Downloading clip '%s' to '%s'"), *ClipName, *OutputPath);

	return HttpGetToFile(DownloadUrl, OutputPath, MoveTemp(ProgressCallback));
}
