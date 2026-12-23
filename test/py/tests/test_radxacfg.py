# SPDX-License-Identifier: GPL-2.0+
"""Exercise the Radxa XBL settings command without changing board settings."""

import pytest


@pytest.mark.buildconfigspec('cmd_radxacfg')
def test_radxacfg_eud(ubman):
    """Reading and reapplying the saved setting should leave both slots alone."""
    state = ubman.run_command('radxacfg eud')
    assert state in ('EUD is on in EarlyConfig', 'EUD is off in EarlyConfig')
    assert 'Usage:' in ubman.run_command('radxacfg eud invalid')
    assert ubman.run_command('radxacfg eud ' + state.split()[2]) == state
    assert ubman.run_command('radxacfg eud') == state
