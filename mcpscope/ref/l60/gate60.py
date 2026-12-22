import os
import sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'loader', 'check'))
import gate  # noqa: E402
sys.exit(gate.main(sys.argv[1:]))
