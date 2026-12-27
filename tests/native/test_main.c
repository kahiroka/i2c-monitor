#include "test.h"

int test_failures;
int test_checks;

void test_json_parse(void);
void test_json_write(void);
void test_capbuf(void);
void test_regmap(void);
void test_monitor_words(void);
void test_monitor_write_read(void);
void test_monitor_errors(void);
void test_monitor_own(void);
void test_target_write(void);
void test_target_addr_mismatch(void);
void test_target_read(void);
void test_target_multibyte_and_flags(void);
void test_target_no_autoinc_sequence(void);
void test_target_commands(void);
void test_target_self_start(void);
void test_target_late_decision(void);
void test_target_stretch_watchdog(void);
void test_device_capture(void);
void test_device_trigger(void);
void test_device_target_mode(void);
void test_device_watcher(void);
void test_command_basic(void);
void test_command_config(void);
void test_command_registers(void);
void test_command_capture(void);

int main(void) {
    RUN(test_json_parse);
    RUN(test_json_write);
    RUN(test_capbuf);
    RUN(test_regmap);
    RUN(test_monitor_words);
    RUN(test_monitor_write_read);
    RUN(test_monitor_errors);
    RUN(test_monitor_own);
    RUN(test_target_write);
    RUN(test_target_addr_mismatch);
    RUN(test_target_read);
    RUN(test_target_multibyte_and_flags);
    RUN(test_target_no_autoinc_sequence);
    RUN(test_target_commands);
    RUN(test_target_self_start);
    RUN(test_target_late_decision);
    RUN(test_target_stretch_watchdog);
    RUN(test_device_capture);
    RUN(test_device_trigger);
    RUN(test_device_target_mode);
    RUN(test_device_watcher);
    RUN(test_command_basic);
    RUN(test_command_config);
    RUN(test_command_registers);
    RUN(test_command_capture);
    printf("\n%d checks, %d failures\n", test_checks, test_failures);
    return test_failures ? 1 : 0;
}
