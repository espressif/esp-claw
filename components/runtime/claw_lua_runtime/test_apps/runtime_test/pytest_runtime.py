# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import pytest
from pytest_embedded import Dut
from pytest_embedded_idf.utils import idf_parametrize


@pytest.mark.generic
@idf_parametrize('target', ['esp32s3'], indirect=['target'])
def test_runtime(dut: Dut) -> None:
    dut.run_all_single_board_cases(timeout=120)


@pytest.mark.host_test
@idf_parametrize('target', ['linux'], indirect=['target'])
def test_runtime_linux(dut: Dut) -> None:
    dut.run_all_single_board_cases(timeout=120)
