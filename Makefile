PYTHON ?= python3

.PHONY: build test bench clean

build:
	$(PYTHON) setup.py build_ext --inplace

test: build
	$(PYTHON) -m pytest -q tests

bench: build
	PYTHONPATH=. $(PYTHON) tools/framepack_bench.py

clean:
	rm -rf build bitshuffle/ext.c bitshuffle/*.so
