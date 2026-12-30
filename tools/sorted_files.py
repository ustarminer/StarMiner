#!/usr/bin/env python3
"""Runs another Python program and gives it the files of every folder in the order of their names.

The build makes the image of the web interface with spiffsgen.py of ESP-IDF. That program takes the files in the
order of the file system, and this order is different from computer to computer. So the same files gave different
images. main/CMakeLists.txt puts this program in front of it:

    python sorted_files.py spiffsgen.py [the arguments of spiffsgen.py]
"""

import os
import runpy
import sys

walk = os.walk


def sorted_walk(*args, **kwargs):
    for folder, folders, files in walk(*args, **kwargs):
        folders.sort()
        yield folder, folders, sorted(files)


if __name__ == "__main__":
    os.walk = sorted_walk
    del sys.argv[0]
    sys.path[0] = os.path.dirname(os.path.abspath(sys.argv[0]))
    runpy.run_path(sys.argv[0], run_name="__main__")
