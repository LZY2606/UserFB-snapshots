"""Build the compiled extensions needed by ``ot.lp`` / ``ot.partial`` in place.

The BSP extension (``ot.bsp.bsp_wrap``) needs the Eigen submodule under
``deps/eigen``, which is not vendored here; it is skipped and ``ot.bsp`` imports
it lazily.  Usage: ``python tools/build_ext_inplace.py``.
"""

import os
import sys

import numpy
from Cython.Build import cythonize
from setuptools import Extension, setup

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

compile_args = ["/O2"] if sys.platform == "win32" else ["-O3", "-std=c++17"]

extensions = [
    Extension(
        name="ot.lp.emd_wrap",
        sources=["ot/lp/emd_wrap.pyx", "ot/lp/EMD_wrapper.cpp"],
        language="c++",
        include_dirs=[numpy.get_include(), os.path.join(ROOT, "ot/lp")],
        extra_compile_args=compile_args,
    ),
    Extension(
        name="ot.partial.partial_cython",
        sources=["ot/partial/partial_cython.pyx"],
        language="c++",
        include_dirs=[numpy.get_include(), os.path.join(ROOT, "ot/partial")],
        extra_compile_args=compile_args,
    ),
]

setup(
    name="pot-inplace",
    script_args=["build_ext", "--inplace", "-j", os.environ.get("BUILD_JOBS", "2")],
    ext_modules=cythonize(extensions, quiet=True),
)
