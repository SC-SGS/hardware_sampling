# allow "python -m HardwareSampling ..." as an alternative to the "hws" console script
import sys

from .cli import main

sys.exit(main())
