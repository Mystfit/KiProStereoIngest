"""
Stereo Video Splitter

Splits stereo video into separate grayscale videos for top and bottom cameras.

Supported input formats:
- anaglyph: Red/blue anaglyph (red=top, cyan=bottom)
- sbs: Side-by-side (left=top, right=bottom)
- tab: Top-and-bottom (top half=top, bottom half=bottom)

Optionally rotates the output and extracts audio.

Supports batch processing of entire folders.

Version: 0.3.0
"""

import argparse
import os
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple, Optional

import ffmpeg
from pymediainfo import MediaInfo


_MSG_PREFIX = '>>>'
_VERSION = '0.3.0'

# Supported input modes
MODE_ANAGLYPH = 'anaglyph'
MODE_SBS = 'sbs'
MODE_TAB = 'tab'
SUPPORTED_MODES = [MODE_ANAGLYPH, MODE_SBS, MODE_TAB]

# Video file extensions recognized for batch processing
VIDEO_EXTENSIONS = {'.mp4', '.mov', '.avi', '.mkv', '.webm', '.mxf'}


class SplitterError(Exception):
    """Exception raised for stereo splitter errors."""
    pass


class VideoInfo(NamedTuple):
    """Video file metadata."""
    file_path: str
    width: int
    height: int
    frame_rate: float
    codec: str
    container: str
    has_audio: bool


class ProcessingOptions(NamedTuple):
    """Options for video processing."""
    input_path: str
    output_dir: str
    mode: str
    rotate: Optional[int]


def _print_msg(msg: str) -> None:
    """Print a message with the standard prefix."""
    print(_MSG_PREFIX, msg)


def _check_ffmpeg() -> None:
    """Check that FFmpeg is available."""
    try:
        subprocess.run(
            ['ffmpeg', '-version'],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=True
        )
    except (subprocess.CalledProcessError, FileNotFoundError):
        raise SplitterError("FFmpeg is not installed or not available on PATH")


def _check_file(file_path: str) -> None:
    """Validate that a file exists."""
    if not os.path.isfile(file_path):
        raise SplitterError(f"File does not exist or is not a regular file: {file_path}")


def _discover_videos(folder: str) -> list:
    """Find all video files in a folder (non-recursive), sorted by name."""
    folder_path = Path(folder)
    videos = [
        str(f) for f in sorted(folder_path.iterdir())
        if f.is_file() and f.suffix.lower() in VIDEO_EXTENSIONS
    ]
    return videos


def _parse_args() -> ProcessingOptions:
    """Parse command-line arguments."""
    parser = argparse.ArgumentParser(
        description='Split stereo video into separate top and bottom camera videos.',
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog='''
Input Modes:
  anaglyph  Red/blue anaglyph format (red=top, cyan=bottom)
            Note: May have channel leakage due to color space conversion
  sbs       Side-by-side format (left=top, right=bottom)
            Recommended for cleanest separation - no color channel mixing
  tab       Top-and-bottom format (top half=top, bottom half=bottom)
            Alternative spatial layout

Examples:
  %(prog)s video.mp4
      Split anaglyph video.mp4 into video/top.mp4 and video/bottom.mp4

  %(prog)s video.mp4 --mode sbs
      Split side-by-side video (left half -> top, right half -> bottom)

  %(prog)s video.mp4 --mode sbs --rotate 90
      Split SBS and rotate 90 degrees clockwise

  %(prog)s video.mp4 --output /path/to/output
      Output to a custom directory

  %(prog)s /path/to/videos/
      Batch process all videos in folder into /path/to/videos_split/

  %(prog)s /path/to/videos/ --output /path/to/output
      Batch process all videos into a custom output directory
'''
    )

    parser.add_argument(
        'input_video',
        help='Path to a stereo video file or a folder of videos for batch processing'
    )

    parser.add_argument(
        '--mode',
        choices=SUPPORTED_MODES,
        default=MODE_ANAGLYPH,
        help='Input video format: anaglyph (default), sbs (side-by-side), or tab (top-and-bottom)'
    )

    parser.add_argument(
        '--rotate',
        type=int,
        choices=[90, 180, 270],
        help='Rotate video clockwise by specified degrees (90, 180, or 270)'
    )

    parser.add_argument(
        '--output',
        help='Custom output directory (default: folder named after input file)'
    )

    parser.add_argument(
        '--version',
        action='version',
        version=f'%(prog)s {_VERSION}'
    )

    args = parser.parse_args()

    # Determine output directory
    input_path = os.path.abspath(args.input_video)
    if args.output:
        output_dir = os.path.abspath(args.output)
    elif os.path.isdir(input_path):
        # Batch mode: default to {folder}_split alongside input folder
        output_dir = str(Path(input_path).parent / (Path(input_path).name + '_split'))
    else:
        # Single file: folder named after video file (without extension)
        input_stem = Path(input_path).stem
        input_parent = Path(input_path).parent
        output_dir = str(input_parent / input_stem)

    return ProcessingOptions(
        input_path=input_path,
        output_dir=output_dir,
        mode=args.mode,
        rotate=args.rotate
    )


def _read_video_info(file_path: str) -> VideoInfo:
    """Extract video metadata using pymediainfo."""
    media_info = MediaInfo.parse(file_path)

    video_track = None
    has_audio = False

    for track in media_info.tracks:
        if track.track_type == 'Video' and video_track is None:
            video_track = track
        elif track.track_type == 'Audio':
            has_audio = True

    if video_track is None:
        raise SplitterError(f"No video track found in file: {file_path}")

    # Get container format from file extension
    container = Path(file_path).suffix.lower().lstrip('.')

    # Get codec name
    codec = video_track.codec_id or video_track.format or 'unknown'

    # Get frame rate
    frame_rate = float(video_track.frame_rate or 30.0)

    return VideoInfo(
        file_path=file_path,
        width=int(video_track.width),
        height=int(video_track.height),
        frame_rate=frame_rate,
        codec=codec.lower(),
        container=container,
        has_audio=has_audio
    )


def _get_rotation_filters(rotate: Optional[int]) -> list:
    """Get FFmpeg filter list for rotation."""
    if rotate is None:
        return []

    if rotate == 90:
        # Clockwise 90 degrees
        return [('transpose', '1')]
    elif rotate == 180:
        # 180 degrees (flip horizontally and vertically)
        return [('hflip', None), ('vflip', None)]
    elif rotate == 270:
        # Clockwise 270 degrees (counter-clockwise 90)
        return [('transpose', '2')]

    return []


def _get_output_dimensions(width: int, height: int, rotate: Optional[int]) -> tuple:
    """Calculate output dimensions after rotation."""
    if rotate in (90, 270):
        return (height, width)
    return (width, height)


def _get_encoder_settings(codec: str, container: str, grayscale: bool = True) -> dict:
    """Get encoder settings to match input format.

    Args:
        codec: Input codec identifier
        container: Input container format
        grayscale: If True, output grayscale video; if False, preserve color
    """
    # Map common codecs to ffmpeg encoders
    codec_lower = codec.lower()

    # Pixel format based on grayscale setting
    pix_fmt_gray = 'gray'
    pix_fmt_color = 'yuv420p'

    # Default to libx264 with good quality
    settings = {
        'c:v': 'libx264',
        'crf': '18',
        'preset': 'medium',
    }

    if 'h264' in codec_lower or 'avc' in codec_lower:
        settings = {
            'c:v': 'libx264',
            'crf': '18',
            'preset': 'medium',
        }
    elif 'hevc' in codec_lower or 'h265' in codec_lower:
        settings = {
            'c:v': 'libx265',
            'crf': '20',
            'preset': 'medium',
        }
    elif 'prores' in codec_lower:
        settings = {
            'c:v': 'prores_ks',
            'profile:v': '3',
        }
        # ProRes has different pixel format options
        pix_fmt_color = 'yuv422p10le'
    elif 'mjpeg' in codec_lower or 'mjpg' in codec_lower:
        settings = {
            'c:v': 'mjpeg',
            'q:v': '2',
        }
        pix_fmt_gray = 'yuvj420p'  # MJPEG uses yuvj range
        pix_fmt_color = 'yuvj420p'
    elif 'vp9' in codec_lower:
        settings = {
            'c:v': 'libvpx-vp9',
            'crf': '20',
            'b:v': '0',
        }

    # Set pixel format based on grayscale flag
    settings['pix_fmt'] = pix_fmt_gray if grayscale else pix_fmt_color

    return settings


def _process_red_channel(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract red channel and save as grayscale video (top)."""
    _print_msg(f"Processing red channel (top) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Convert to RGB format first (required for extractplanes with r/g/b)
    stream = stream.filter('format', 'rgb24')

    # Isolate red channel completely by zeroing out green and blue
    # This eliminates any ghosting from the cyan channel
    stream = stream.filter(
        'colorchannelmixer',
        rr=1, rg=0, rb=0,  # Red output = only input red
        gr=0, gg=0, gb=0,  # Green output = 0
        br=0, bg=0, bb=0   # Blue output = 0
    )

    # Extract red channel to grayscale
    stream = stream.filter('extractplanes', 'r')

    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing red channel: {e.stderr.decode() if e.stderr else str(e)}")


def _process_cyan_channel(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract cyan channel (blue + green average) and save as grayscale video (bottom)."""
    _print_msg(f"Processing cyan channel (bottom) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Convert to RGB format first for accurate color channel access
    stream = stream.filter('format', 'rgb24')

    # First, zero out the red channel to eliminate ghosting from top view
    # Then average blue and green channels for cyan
    # This creates a grayscale output by mixing B and G equally, ignoring R completely
    stream = stream.filter(
        'colorchannelmixer',
        rr=0, rg=0.5, rb=0.5,  # Red output = 0.5*G + 0.5*B (no input red)
        gr=0, gg=0.5, gb=0.5,  # Green output = 0.5*G + 0.5*B (no input red)
        br=0, bg=0.5, bb=0.5   # Blue output = 0.5*G + 0.5*B (no input red)
    )

    # Convert to grayscale format
    stream = stream.filter('format', 'gray')

    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing cyan channel: {e.stderr.decode() if e.stderr else str(e)}")


# =============================================================================
# Side-by-Side (SBS) Mode Processing
# =============================================================================

def _process_sbs_left(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract left half of side-by-side video (top camera)."""
    _print_msg(f"Processing left half (top) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Crop left half: crop=width:height:x:y
    # Left half starts at x=0, width is half of input
    half_width = video_info.width // 2
    stream = stream.filter('crop', half_width, video_info.height, 0, 0)
    stream = stream.filter('scale', video_info.width, video_info.height)
    stream = stream.filter('setsar', '1/1')

    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings (preserve color)
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container, grayscale=False)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing left half: {e.stderr.decode() if e.stderr else str(e)}")


def _process_sbs_right(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract right half of side-by-side video (bottom camera)."""
    _print_msg(f"Processing right half (bottom) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Crop right half: crop=width:height:x:y
    # Right half starts at x=half_width
    half_width = video_info.width // 2
    stream = stream.filter('crop', half_width, video_info.height, half_width, 0)
    stream = stream.filter('scale', video_info.width, video_info.height)
    stream = stream.filter('setsar', '1/1')
    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings (preserve color)
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container, grayscale=False)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing right half: {e.stderr.decode() if e.stderr else str(e)}")


# =============================================================================
# Top-and-Bottom (TAB) Mode Processing
# =============================================================================

def _process_tab_top(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract top half of top-and-bottom video (top camera)."""
    _print_msg(f"Processing top half (top) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Crop top half: crop=width:height:x:y
    # Top half starts at y=0, height is half of input
    half_height = video_info.height // 2
    stream = stream.filter('crop', video_info.width, half_height, 0, 0)

    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings (preserve color)
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container, grayscale=False)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing top half: {e.stderr.decode() if e.stderr else str(e)}")


def _process_tab_bottom(
    input_path: str,
    output_path: str,
    video_info: VideoInfo,
    rotate: Optional[int]
) -> None:
    """Extract bottom half of top-and-bottom video (bottom camera)."""
    _print_msg(f"Processing bottom half (bottom) -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)

    # Crop bottom half: crop=width:height:x:y
    # Bottom half starts at y=half_height
    half_height = video_info.height // 2
    stream = stream.filter('crop', video_info.width, half_height, 0, half_height)

    # Apply rotation if specified
    for filter_name, filter_value in _get_rotation_filters(rotate):
        if filter_value:
            stream = stream.filter(filter_name, filter_value)
        else:
            stream = stream.filter(filter_name)

    # Get encoder settings (preserve color)
    encoder_settings = _get_encoder_settings(video_info.codec, video_info.container, grayscale=False)

    # Build output
    stream = stream.output(
        output_path,
        an=None,  # No audio
        **encoder_settings
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error processing bottom half: {e.stderr.decode() if e.stderr else str(e)}")


# =============================================================================
# Audio Extraction
# =============================================================================

def _extract_audio(input_path: str, output_path: str) -> None:
    """Extract audio track to WAV file."""
    _print_msg(f"Extracting audio -> {output_path}")

    stream = ffmpeg.input(input_path, apply_cropping=0)
    stream = stream.output(
        output_path,
        vn=None,  # No video
        acodec='pcm_s16le',
        ar='48000'
    )

    stream = ffmpeg.overwrite_output(stream)

    try:
        ffmpeg.run(stream, capture_stdout=True, capture_stderr=True)
    except ffmpeg.Error as e:
        raise SplitterError(f"FFmpeg error extracting audio: {e.stderr.decode() if e.stderr else str(e)}")


def _get_mode_description(mode: str) -> str:
    """Get human-readable description of mode."""
    descriptions = {
        MODE_ANAGLYPH: "anaglyph (red=top, cyan=bottom)",
        MODE_SBS: "side-by-side (left=top, right=bottom)",
        MODE_TAB: "top-and-bottom (top=top, bottom=bottom)"
    }
    return descriptions.get(mode, mode)


def _get_per_eye_dimensions(video_info: VideoInfo, mode: str) -> tuple:
    """Calculate per-eye dimensions based on input mode."""
    if mode == MODE_SBS:
        # Side-by-side: each eye is half width
        return (video_info.width // 2, video_info.height)
    elif mode == MODE_TAB:
        # Top-and-bottom: each eye is half height
        return (video_info.width, video_info.height // 2)
    else:
        # Anaglyph: full frame for each eye
        return (video_info.width, video_info.height)


def _process_single_video(input_path: str, output_dir: str, mode: str, rotate: Optional[int]) -> None:
    """Process a single stereo video file.

    Raises SplitterError on failure.
    """
    _check_file(input_path)

    # Read video info
    _print_msg(f"Reading video info: {input_path}")
    video_info = _read_video_info(input_path)

    _print_msg(f"  Input resolution: {video_info.width}x{video_info.height}")
    _print_msg(f"  Frame rate: {video_info.frame_rate} fps")
    _print_msg(f"  Codec: {video_info.codec}")
    _print_msg(f"  Has audio: {video_info.has_audio}")
    _print_msg(f"  Mode: {_get_mode_description(mode)}")

    # Calculate per-eye dimensions
    eye_w, eye_h = _get_per_eye_dimensions(video_info, mode)
    _print_msg(f"  Per-eye resolution: {eye_w}x{eye_h}")

    if rotate:
        out_w, out_h = _get_output_dimensions(eye_w, eye_h, rotate)
        _print_msg(f"  Rotation: {rotate} degrees clockwise")
        _print_msg(f"  Output resolution: {out_w}x{out_h}")

    # Create output directory
    os.makedirs(output_dir, exist_ok=True)
    _print_msg(f"Output directory: {output_dir}")

    # Determine output file extension
    ext = video_info.container
    if ext in ('mov', 'qt'):
        ext = 'mov'
    elif ext in ('avi',):
        ext = 'avi'
    else:
        ext = 'mp4'  # Default to mp4 for most formats

    # Define output paths
    top_path = os.path.join(output_dir, f"top.{ext}")
    bottom_path = os.path.join(output_dir, f"bottom.{ext}")

    # Process based on mode
    if mode == MODE_ANAGLYPH:
        _process_red_channel(input_path, top_path, video_info, rotate)
        _process_cyan_channel(input_path, bottom_path, video_info, rotate)
    elif mode == MODE_SBS:
        _process_sbs_left(input_path, bottom_path, video_info, rotate)
        _process_sbs_right(input_path, top_path, video_info, rotate)
    elif mode == MODE_TAB:
        _process_tab_top(input_path, top_path, video_info, rotate)
        _process_tab_bottom(input_path, bottom_path, video_info, rotate)

    # Extract audio if present
    if video_info.has_audio:
        audio_path = os.path.join(output_dir, "audio1.wav")
        _extract_audio(input_path, audio_path)
    else:
        _print_msg("No audio track found, skipping audio extraction")


def main() -> int:
    """Main entry point."""
    try:
        # Parse arguments
        options = _parse_args()

        _print_msg(f"Stereo Video Splitter v{_VERSION}")
        _check_ffmpeg()

        input_path = options.input_path

        # Single file mode
        if os.path.isfile(input_path):
            _process_single_video(
                input_path, options.output_dir, options.mode, options.rotate
            )
            _print_msg("Done!")
            return 0

        # Batch folder mode
        if not os.path.isdir(input_path):
            raise SplitterError(f"Path is not a file or directory: {input_path}")

        videos = _discover_videos(input_path)
        if not videos:
            raise SplitterError(
                f"No video files found in: {input_path}\n"
                f"  Supported extensions: {', '.join(sorted(VIDEO_EXTENSIONS))}"
            )

        total = len(videos)
        _print_msg(f"Found {total} video(s) in: {input_path}")
        _print_msg(f"Output root: {options.output_dir}")

        succeeded = 0
        failed = 0
        failed_files = []

        for i, video_path in enumerate(videos, 1):
            video_name = Path(video_path).name
            video_stem = Path(video_path).stem
            video_output_dir = os.path.join(options.output_dir, video_stem)

            _print_msg(f"\n--- [{i}/{total}] {video_name} ---")
            try:
                _process_single_video(
                    video_path, video_output_dir, options.mode, options.rotate
                )
                succeeded += 1
            except SplitterError as e:
                print(f"Error processing {video_name}: {e}", file=sys.stderr)
                failed += 1
                failed_files.append(video_name)

        # Print summary
        _print_msg(f"\n{'='*40}")
        _print_msg(f"Batch complete: {succeeded} succeeded, {failed} failed out of {total}")
        if failed_files:
            _print_msg("Failed files:")
            for name in failed_files:
                _print_msg(f"  - {name}")

        return 1 if failed else 0

    except SplitterError as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nOperation cancelled by user", file=sys.stderr)
        return 130


if __name__ == '__main__':
    sys.exit(main())
