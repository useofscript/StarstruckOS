#include "security_source.h"

static void clear_view(struct starstruck_security_view *view)
{
    volatile uint8_t *bytes = (volatile uint8_t *)view;
    uint32_t i;
    for (i = 0U; i < (uint32_t)sizeof(*view); ++i)
        bytes[i] = 0U;
}

int starstruck_security_view(const struct starstruck_security_backend *backend,
                             struct starstruck_security_view *out)
{
    if (out == 0)
        return 0;
    clear_view(out);
    if (backend == 0 || backend->view == 0)
        return 0;
    if (!backend->view(backend->context, out)) {
        clear_view(out);
        return 0;
    }
    /* Never trust an out-of-range value from the other side. */
    if (out->secure_boot >= STARSTRUCK_SECURITY_SECURE_BOOT_COUNT ||
        out->boot_check >= STARSTRUCK_SECURITY_BOOT_CHECK_COUNT ||
        out->recovery >= STARSTRUCK_SECURITY_RECOVERY_COUNT ||
        out->last_problem >= STARSTRUCK_SECURITY_PROBLEM_COUNT ||
        out->threat_check >= STARSTRUCK_SECURITY_THREAT_COUNT) {
        clear_view(out);
        return 0;
    }
    return 1;
}

uint32_t starstruck_security_command(const struct starstruck_security_backend *backend,
                                     uint32_t command)
{
    uint32_t result;
    if (backend == 0 || backend->command == 0 ||
        command >= STARSTRUCK_SECURITY_COMMAND_COUNT)
        return STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED;
    result = backend->command(backend->context, command);
    if (result >= STARSTRUCK_SECURITY_ERROR_COUNT)
        return STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED;
    return result;
}

static int placeholder_view(void *context, struct starstruck_security_view *out)
{
    const struct starstruck_security_placeholder *p =
        (const struct starstruck_security_placeholder *)context;
    const volatile uint8_t *from = (const volatile uint8_t *)&p->state;
    volatile uint8_t *to = (volatile uint8_t *)out;
    uint32_t i;
    for (i = 0U; i < (uint32_t)sizeof(*out); ++i)
        to[i] = from[i];
    return 1;
}

static uint32_t placeholder_command(void *context, uint32_t command)
{
    (void)context;
    (void)command;
    /* Nothing behind the buttons yet: say so instead of pretending. */
    return STARSTRUCK_SECURITY_ERROR_NOT_CONNECTED;
}

void starstruck_security_placeholder_init(
    struct starstruck_security_placeholder *placeholder,
    struct starstruck_security_backend *backend)
{
    if (placeholder == 0)
        return;
    /* All zero is "unknown" for every fact and "not built" for the threat
     * check, so nothing claims protection this machine may not have. */
    clear_view(&placeholder->state);
    placeholder->state.generation = 1U;
    placeholder->state.sample_data = 1U;
    if (backend != 0) {
        backend->context = placeholder;
        backend->view = placeholder_view;
        backend->command = placeholder_command;
    }
}
