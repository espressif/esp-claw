#!/usr/bin/env python3
"""Check pre-IDF board routing and stale partition configuration in isolation."""
import subprocess
import sys
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock

APP = Path(__file__).resolve().parents[4]
BOARD = Path(__file__).resolve().parents[1]


class IsolationTests(unittest.TestCase):
    def test_stale_saved_dram_profile_fails_before_sdk_patching(self):
        options = ['SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY', 'ESP_IRIS_WIRE_BUFFERS_PSRAM',
                   'ESP_IRIS_USB_FIFO_PSRAM', 'ESP_IRIS_LOG_RING_STORAGE_PSRAM', 'SPI_FLASH_AUTO_SUSPEND',
                   'SPI_FLASH_PLACE_FUNCTIONS_IN_IRAM']
        for stale in options:
            with self.subTest(stale=stale), tempfile.TemporaryDirectory() as directory:
                script = Path(directory) / 'test.cmake'
                settings = {key: key != 'SPI_FLASH_PLACE_FUNCTIONS_IN_IRAM' for key in options}
                settings[stale] = not settings[stale]
                script.write_text('''set(CONFIG_I2S_ISR_IRAM_SAFE ON)
set(CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM 16)
set(CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM 32)
set(CONFIG_ESP_WIFI_RX_BA_WIN 16)
''' + ''.join(f'set(CONFIG_{key} {"ON" if enabled else "OFF"})\n'
              for key, enabled in settings.items()) + f'include("{BOARD}/idf_compat.cmake")\n')
                result = subprocess.run(['cmake', '-P', str(script)], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(f'requires CONFIG_{stale}=', result.stderr)

    def test_unsafe_saved_driver_settings_fail_before_sdk_patching(self):
        cases = [('OFF', 16, 32, 16, 'requires CONFIG_I2S_ISR_IRAM_SAFE=y'),
                 ('ON', 3, 6, 3, 'requires the PSRAM Wi-Fi RX profile')]
        for iram, static_rx, dynamic_rx, ba_window, message in cases:
            with self.subTest(iram=iram, static_rx=static_rx), tempfile.TemporaryDirectory() as directory:
                script = Path(directory) / 'test.cmake'
                script.write_text(f'''set(CONFIG_I2S_ISR_IRAM_SAFE {iram})
set(CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM {static_rx})
set(CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM {dynamic_rx})
set(CONFIG_ESP_WIFI_RX_BA_WIN {ba_window})
include("{BOARD}/idf_compat.cmake")
''')
                result = subprocess.run(['cmake', '-P', str(script)], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)

    def test_setup_with_existing_checkout(self):
        spec = importlib.util.spec_from_file_location('mosaico_board_tools', BOARD / 'mosaico.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            checkout = root / 'utils'
            checkout.mkdir()
            python = root / 'host-env/bin/python'
            python.parent.mkdir(parents=True)
            python.touch()
            with mock.patch.object(module, 'UTILS', checkout), \
                 mock.patch.object(module, 'HOST_PYTHON', python), \
                 mock.patch.object(module, 'check_utils'), \
                 mock.patch.object(module.subprocess, 'run') as run:
                module.setup()
            run.assert_called_once()
            self.assertEqual(run.call_args.args[0][:4], [str(python), '-m', 'pip', 'install'])

    def test_pinned_tools_accept_device_registry(self):
        utils = BOARD / '.deps/esp-mosaico-utils/mosaico-tools'
        if not utils.exists():
            self.skipTest('Run board setup to test the pinned registry loader')
        sys.path.insert(0, str(utils / 'tools'))
        from mosaico_cli.workspace import load_workspace
        from mosaico_cli.registry import select_model
        model = select_model(load_workspace(utils, explicit=str(BOARD)), None)
        self.assertEqual(model.target, 'esp32s31')
        self.assertTrue(model.preview_target)
        self.assertEqual(model.recovery_usb_ids[0]['pid'], '0x0020')

    def test_other_board_does_not_load_mosaico(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            generated = root / 'components/gen_bmgr_codes'
            generated.mkdir(parents=True)
            other = APP / 'boards/espressif/esp32_S3_DevKitC_1'
            (generated / 'CMakeLists.txt').write_text(f'message(STATUS "Board Path: {other}")\n')
            script = root / 'test.cmake'
            script.write_text(f'''set(CMAKE_SOURCE_DIR "{root}")
include("{APP}/tools/cmake/selected_board.cmake")
if(EXTRA_COMPONENT_DIRS OR EDGE_AGENT_BOOTLOADER_COMPONENT_DIRS OR MOSAICO_UTILS_ROOT)
    message(FATAL_ERROR "Unselected board loaded Mosaico dependencies")
endif()
if(NOT EDGE_AGENT_STORAGE_FLASH_ARGS STREQUAL "FLASH_IN_PROJECT")
    message(FATAL_ERROR "Other board DATA flash behavior changed")
endif()
if(NOT EDGE_AGENT_BOARD_PATH STREQUAL "{other}")
    message(FATAL_ERROR "Board selection parser failed")
endif()
''')
            subprocess.run(['cmake', '-P', str(script)], check=True, capture_output=True)

    def test_partition_offset_override_is_board_local(self):
        for mosaico in (False, True):
            with self.subTest(mosaico=mosaico), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                generated = root / 'components/gen_bmgr_codes'
                generated.mkdir(parents=True)
                (root / 'build').mkdir()
                (root / 'partitions_16MB.csv').touch()
                (generated / 'board_manager.defaults').write_text(
                    'CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y\n' +
                    ('CONFIG_PARTITION_TABLE_OFFSET=0x8000\n' if mosaico else ''))
                (root / 'sdkconfig').write_text('CONFIG_KEEP=y\nCONFIG_PARTITION_TABLE_OFFSET=0x9000\n')
                script = root / 'test.cmake'
                script.write_text(f'''set(CMAKE_SOURCE_DIR "{root}")
set(CMAKE_BINARY_DIR "{root}/build")
include("{APP}/tools/cmake/flash_partition_defaults.cmake")
''')
                subprocess.run(['cmake', '-P', str(script)], check=True, capture_output=True)
                config = (root / 'sdkconfig').read_text()
                defaults = (root / 'build/edge_agent_partition_auto.defaults').read_text()
                self.assertIn('CONFIG_KEEP=y', config)
                self.assertEqual('CONFIG_PARTITION_TABLE_OFFSET=0x9000' in config, not mosaico)
                self.assertEqual('CONFIG_PARTITION_TABLE_OFFSET=0x8000' in defaults, mosaico)


if __name__ == '__main__':
    unittest.main()
