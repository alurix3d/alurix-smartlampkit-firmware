# Smart Lamp Kit — Host Unit Tests Makefile

BUILD_DIR = build
COVERAGE_DIR = $(BUILD_DIR)/coverage

.PHONY: all clean build test test-python test-page test-z2m-converter coverage view-coverage

all: build test

clean:
	rm -rf $(BUILD_DIR)

build:
	mkdir -p $(BUILD_DIR)
	cd $(BUILD_DIR) && cmake ..
	cmake --build $(BUILD_DIR)

test: build test-python test-page test-z2m-converter
	cd $(BUILD_DIR) && ctest --output-on-failure --output-junit test-results.xml

# Python static-verification suites. These are plain unittest/script files run
# directly, not CTest entries — CTest here compiles and runs the Unity/C suites
# only. Discovered by wildcard so a new test_*.py is picked up with no edit here.
# Needs pyserial, paramiko and pyyaml, as the CI quality job installs: without
# them the bridge suites fail with ModuleNotFoundError, not a real failure.
test-python:
	@fail=0; count=0; \
	for t in $(wildcard test_*.py); do \
		count=$$((count + 1)); \
		echo "── $$t"; \
		python3 $$t || fail=1; \
	done; \
	if [ $$count -eq 0 ]; then \
		echo "❌ No Python host suites found — the wildcard matched nothing."; \
		exit 1; \
	fi; \
	if [ $$fail -ne 0 ]; then echo "❌ Python host suites failed"; exit 1; fi; \
	echo "✅ All $$count Python host suites passed."

# Page tests (BUG-384): the setup portal's page script executed in jsdom under
# Node's test runner, against a mocked portal API. Lives in page/ as its own
# small npm package so the C and Python suites need no Node toolchain. CI runs
# the same two commands in the `quality` job. The public snapshot does not carry
# page/ (see export_public_snapshot.py), so the target reports a skip there.
test-page:
	@if [ ! -d page ]; then \
		echo "⏭️  Skipping page tests (directory absent in public snapshot)."; \
		exit 0; \
	fi; \
	command -v npm >/dev/null 2>&1 || { echo "❌ npm not found — Node 22+ is needed for the page tests (firmware/tests/host/page)"; exit 1; }; \
	[ -d page/node_modules ] || (cd page && npm ci --no-fund --no-audit); \
	cd page && npm test

# Zigbee2MQTT external converter tests (BUG-464): loads upstream/zigbee2mqtt/alurix_lamp.js
# into zigbee-herdsman-converters pinned to the version shipped in Zigbee2MQTT 2.14.2.
# Skips reported if z2m-converter/ is absent (public snapshot) or node/npm is missing.
test-z2m-converter:
	@if [ ! -d z2m-converter ]; then \
		echo "⏭️  Skipping z2m-converter tests (directory absent in public snapshot)."; \
		exit 0; \
	fi; \
	if ! command -v node >/dev/null 2>&1 || ! command -v npm >/dev/null 2>&1; then \
		echo "⏭️  Skipping z2m-converter tests (node/npm not installed on this host)."; \
		exit 0; \
	fi; \
	[ -d z2m-converter/node_modules ] || (cd z2m-converter && npm ci --no-fund --no-audit); \
	cd z2m-converter && npm test

coverage:
	mkdir -p $(BUILD_DIR)
	cd $(BUILD_DIR) && cmake .. -DENABLE_COVERAGE=ON
	cmake --build $(BUILD_DIR)
	cd $(BUILD_DIR) && ctest --output-on-failure --output-junit test-results.xml
	# Capture coverage data. Mocks and stubs are excluded here, not only in the
	# --remove below: with gcc 15 (the Linux CI runner, BUG-394) lcov 2 stops with an
	# "inconsistent" error on mocks/led_strip.h, whose #if/#else defines the
	# same inline function twice — data the --remove step discarded anyway.
	lcov --capture --directory $(BUILD_DIR) --output-file $(BUILD_DIR)/coverage.info --rc branch_coverage=1 --ignore-errors deprecated --exclude '*/mocks/*' --exclude '*/stubs/*'
	# Filter out mocks, tests, and standard libraries (keep only firmware/shared)
	lcov --remove $(BUILD_DIR)/coverage.info '/usr/*' '/Library/*' '*/mocks/*' '*/stubs/*' '*/test_*.c' '*/_deps/unity*' --output-file $(BUILD_DIR)/coverage_filtered.info --rc branch_coverage=1 --ignore-errors unused --ignore-errors deprecated
	# Generate HTML report
	genhtml $(BUILD_DIR)/coverage_filtered.info --output-directory $(COVERAGE_DIR) --branch-coverage
	@echo ""
	@echo "✅ Coverage report generated in $(COVERAGE_DIR)/index.html"

view-coverage: coverage
	open $(COVERAGE_DIR)/index.html || xdg-open $(COVERAGE_DIR)/index.html || echo "Open $(COVERAGE_DIR)/index.html in your browser"
