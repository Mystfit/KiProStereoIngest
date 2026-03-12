"""
Python wrapper classes for the KiPro Stereo Video Ingest device.

Provides a convenience wrapper around the C++ UKiProStereoIngestDevice
for use in scripted ingest workflows.
"""

from itertools import count

import unreal

from capture.devices import LiveLinkHubCaptureDevice


_DEFAULT_TIMEOUT = 30


class KiProStereoIngestDeviceBase(LiveLinkHubCaptureDevice):
    """Base wrapper for KiPro stereo ingest devices."""

    _num_instances_by_class = {}

    # noinspection PyMethodOverriding
    def __init_subclass__(cls, **kwargs):
        super().__init_subclass__(**kwargs)
        cls._num_instances_by_class[cls] = count(1)

    @classmethod
    def _default_name(cls):
        return '{}_{}'.format(cls.__name__, next(cls._num_instances_by_class[cls]))

    def __init__(
        self,
        kipro_address: str,
        split_mode: str = 'sbs',
        *,
        download_directory: str = '',
        name: str = None,
        start_timeout: int = _DEFAULT_TIMEOUT
    ):
        """
        :param kipro_address: IP address of the KiPro device (e.g. "192.168.1.100")
        :param split_mode: Stereo video format - 'anaglyph', 'sbs', or 'tab'
        :param download_directory: Local directory for downloaded/split files
        :param name: Device name
        :param start_timeout: Start timeout (in seconds)
        """
        device_name = name if name is not None else self._default_name()

        # Map string mode to enum
        mode_map = {
            'anaglyph': 0,  # EKiProSplitMode::Anaglyph
            'sbs': 1,       # EKiProSplitMode::SideBySide
            'tab': 2,       # EKiProSplitMode::TopAndBottom
        }

        settings = unreal.KiProStereoIngestDeviceSettings()
        settings.display_name = device_name
        settings.ki_pro_address = kipro_address
        settings.split_mode = mode_map.get(split_mode, 1)
        settings.download_directory.path = download_directory

        factory = unreal.LiveLinkHubCaptureDeviceFactory()
        device = factory.create_device_by_class(
            device_name,
            unreal.KiProStereoIngestDevice.static_class(),
            settings
        )

        super().__init__(device, start_timeout)


class KiProStereoIngestDevice(KiProStereoIngestDeviceBase):
    """Convenience wrapper for KiPro Stereo Video Ingest devices."""

    def __init__(
        self,
        kipro_address: str,
        split_mode: str = 'sbs',
        *,
        download_directory: str = '',
        name: str = None,
        start_timeout: int = _DEFAULT_TIMEOUT
    ):
        """
        :param kipro_address: IP address of the KiPro device
        :param split_mode: Stereo format - 'anaglyph', 'sbs', or 'tab'
        :param download_directory: Local directory for downloaded/split files
        :param name: Device name
        :param start_timeout: Start timeout (in seconds)
        """
        super().__init__(
            kipro_address,
            split_mode,
            download_directory=download_directory,
            name=name,
            start_timeout=start_timeout
        )
