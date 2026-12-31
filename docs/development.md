# Datadog C++ Tracer Development Processes

## Test

Pass `-DDD_TRACE_BUILD_TESTING=1` to `cmake` to include the unit tests in the build.

The resulting unit test executable is `test/tests` within the build directory.

```shell
cmake -B build -DDD_TRACE_BUILD_TESTING=1 .
cmake --build build -j
./build/test/tests
```

Alternatively, [bin/test](../bin/test) is provided for convenience.

## Code Style

C++ code is formatted using `clang-format-14`. Before submitting code changes, run the following
command:

```shell
bin/format
```

To check formatting without writing files:

```shell
bin/check-format
```

To format Python code:

```shell
bin/format-python
```

## Static Analysis

C++ code is analyzed with Clang Tidy. Run it with:

```shell
bin/check-tidy
```

Python type hints are checked with MyPy, and formatting with `yapf`. Run both with:

```shell
bin/check-python
```

## Configuration Keys

Follow [configuration_keys.md](configuration_keys.md) when adding or changing a configuration key.
