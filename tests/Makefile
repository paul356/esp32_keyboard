CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
INCLUDES = -I../components/ble/include
POLICY_SRC = ../components/ble/ble_recovery_policy.c
TEST_BIN = test_ble_recovery_policy

.PHONY: all test check clean

all: $(TEST_BIN)

$(TEST_BIN): test_ble_recovery_policy.c $(POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(POLICY_SRC) test_ble_recovery_policy.c -o $(TEST_BIN)

test: $(TEST_BIN) check
	./$(TEST_BIN)

check:
	@python3 check_static.py ..

clean:
	rm -f $(TEST_BIN)
