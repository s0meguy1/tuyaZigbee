# Source-contract checks: wiring, attribute tables, the converter's effect list,
# the OTA warnings and no device identity in the published tree. Host only.
#
# What the lamp DOES (level, on/off, colour, power cuts) is tested by running the
# real code in ../lamp_hosttest. The two C tests that used to live here, with
# their stand-in SDK headers, moved there in build 45.

.PHONY: check
check:
	python3 test_build19_source.py

.PHONY: clean
clean:
	rm -rf __pycache__
