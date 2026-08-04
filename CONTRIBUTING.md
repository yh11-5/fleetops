# Contributing

## Build

```bash
source /opt/ros/jazzy/setup.bash
colcon build --packages-select fleetcomm --cmake-args -DBUILD_TESTS=ON
```

## Run Tests

```bash
FASTDDS_STATISTICS=0 ./build/fleetcomm/test_fleetcomm
FASTDDS_STATISTICS=0 ./build/fleetcomm/test_benchmark
```

## Code Style

- C++20
- 4 spaces indentation
- PascalCase for types, camelCase for functions
- Include guards: `#pragma once`
- Comments in Chinese or English, keep consistent

## Pull Request

1. Ensure all tests pass
2. Update README if adding features
3. Describe the change and motivation
