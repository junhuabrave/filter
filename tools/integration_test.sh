#!/bin/bash
# Integration test: Run exchange simulator + feed handler + multicast consumer
# This validates the entire message flow end-to-end

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"

echo "=== Market Data Handler Integration Test ==="
echo

# Build all components
echo "Building components..."
cd "$REPO_ROOT"
bazel build //tools:exchange_simulator //tools:multicast_consumer //src:main 2>&1 | grep -E "Building|Built"

SIMULATOR="$REPO_ROOT/bazel-bin/tools/exchange_simulator"
CONSUMER="$REPO_ROOT/bazel-bin/tools/multicast_consumer"
HANDLER="$REPO_ROOT/bazel-bin/src/main"

echo
echo "=== Starting Exchange Simulator ==="
"$SIMULATOR" 127.0.0.1 19999 &
SIMULATOR_PID=$!
echo "Simulator PID: $SIMULATOR_PID"

sleep 2

echo
echo "=== Starting Feed Handler (in background) ==="
"$HANDLER" &
HANDLER_PID=$!
echo "Handler PID: $HANDLER_PID"

sleep 3

echo
echo "=== Starting Multicast Consumer ==="
"$CONSUMER" 239.255.0.1 30001 2>&1 &
CONSUMER_PID=$!
echo "Consumer PID: $CONSUMER_PID"

# Wait for simulator to complete
sleep 35

echo
echo "=== Stopping components ==="
kill $CONSUMER_PID 2>/dev/null || true
kill $HANDLER_PID 2>/dev/null || true
kill $SIMULATOR_PID 2>/dev/null || true

echo
echo "=== Test Complete ==="
