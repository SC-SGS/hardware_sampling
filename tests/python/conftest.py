import os
import sys

import pytest

DATA_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")


@pytest.fixture
def data_file():
    def _path(name):
        return os.path.join(DATA_DIR, name)
    return _path


@pytest.fixture
def hws_cli():
    """Command prefix to run the hws CLI of the installed package."""
    return [sys.executable, "-m", "HardwareSampling"]
