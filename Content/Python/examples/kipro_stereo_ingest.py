"""
Example: KiPro Stereo Video Ingest

Downloads stereo video from an AJA KiPro device, splits it into
separate top/bottom camera videos, and ingests into Unreal Engine.

Usage:
    python kipro_stereo_ingest.py --kipro-address 192.168.1.100 --split-mode sbs
"""

import argparse
import os
import socket
import sys
import tempfile

import unreal

from kipro.kipro_devices import KiProStereoIngestDevice
from capture.ingest import ingest_takes
from capture.unreal_endpoint_manager import UnrealEndpointManager


def print_diagnostic_info():
    banner_width = 120

    unreal.log('-' * banner_width)
    unreal.log('KiPro Stereo Video Ingest')
    unreal.log('-' * banner_width)

    unreal.log('Script: {}'.format(sys.argv[0]))
    unreal.log('Executing from {}'.format(os.getcwd()))
    unreal.log('Module search paths:')

    for path in sys.path:
        unreal.log(os.path.abspath(path))

    unreal.log('-' * banner_width)


def main():
    parser = argparse.ArgumentParser(description='KiPro Stereo Video Ingest')
    parser.add_argument(
        '--kipro-address',
        required=True,
        type=str,
        help='IP address of the KiPro device (e.g. 192.168.1.100)'
    )
    parser.add_argument(
        '--split-mode',
        type=str,
        default='sbs',
        choices=['anaglyph', 'sbs', 'tab'],
        help='Stereo video format: anaglyph, sbs (side-by-side), or tab (top-and-bottom)'
    )
    parser.add_argument(
        '--download-directory',
        type=str,
        default='',
        help='Local directory for downloaded clips and split output'
    )

    args = parser.parse_args()

    print_diagnostic_info()

    # Connect to a local Unreal client for upload
    unreal_hostname = socket.gethostname()

    with UnrealEndpointManager(connect_timeout=10) as endpoint_manager:
        endpoint_manager.wait_for_endpoint_by_host_name(
            unreal_hostname,
            discovery_timeout=120
        )

        unreal.log(f'Discovered {unreal_hostname}')

        settings = unreal.IngestCapability_Options()
        settings.working_directory = os.path.join(tempfile.gettempdir(), 'KiProStereoIngestConversion')
        settings.audio.format = 'wav'
        settings.audio.file_name_prefix = 'audio'
        settings.video.format = 'jpeg'
        settings.video.file_name_prefix = 'frame'
        settings.upload_host_name = unreal_hostname

        with KiProStereoIngestDevice(
            args.kipro_address,
            args.split_mode,
            download_directory=args.download_directory
        ) as kipro_device:
            ingest_takes(kipro_device, settings)


if __name__ == '__main__':
    main()
