PYTHON ?= python3

.PHONY: build repro test

build:
	SETUPTOOLS_SCM_PRETEND_VERSION=1.1.10 $(PYTHON) setup.py build_ext --inplace -q

repro: build
	$(PYTHON) scripts/offset_repro.py

test: build
	PYTHONPATH=src $(PYTHON) -m pytest -q tests/test_detection.py
