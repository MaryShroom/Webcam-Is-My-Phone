EXPOSURE:<float_ev>        # e.g. EXPOSURE:-0.5  (0 = auto exposure)
ISO:<int_iso>              # e.g. ISO:400       (0 = auto ISO/AE)
AF_LOCK:<0|1>              # 1 = CONTROL_AF_MODE_OFF / locked, 0 = continuous
TORCH:<0|1>                # FLASH_MODE_TORCH vs OFF
ZOOM:<float_ratio>         # clamped to [minZoom, maxZoom] via CONTROL_ZOOM_RATIO
BITRATE:<int_bps>          # MediaCodec PARAMETER_KEY_VIDEO_BITRATE
CAM_SWITCH:<back|front>    # reopen CameraDevice with matching lens facing
