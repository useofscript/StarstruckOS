#include "update_source.h"

static void clear_view(struct starstruck_update_view *view)
{
    volatile uint8_t *bytes = (volatile uint8_t *)view;
    uint32_t i;
    for (i = 0U; i < (uint32_t)sizeof(*view); ++i)
        bytes[i] = 0U;
}

int starstruck_update_view(const struct starstruck_update_backend *backend,
                           struct starstruck_update_view *out)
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
    if (out->status >= STARSTRUCK_UPDATE_STATUS_COUNT ||
        out->rollback >= STARSTRUCK_UPDATE_ROLLBACK_COUNT) {
        clear_view(out);
        return 0;
    }
    return 1;
}

uint32_t starstruck_update_command(const struct starstruck_update_backend *backend,
                                   uint32_t command, uint32_t arg)
{
    uint32_t result;
    if (backend == 0 || backend->command == 0 ||
        command >= STARSTRUCK_UPDATE_COMMAND_COUNT)
        return STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED;
    result = backend->command(backend->context, command, arg);
    if (result >= STARSTRUCK_UPDATE_ERROR_COUNT)
        return STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED;
    return result;
}

/* Top line as update_settings::page_status would give for this machine. */
static void placeholder_status(struct starstruck_update_view *state)
{
    state->status = state->auto_check != 0U ?
        STARSTRUCK_UPDATE_STATUS_UP_TO_DATE :
        STARSTRUCK_UPDATE_STATUS_CHECKS_OFF;
}

static int placeholder_view(void *context, struct starstruck_update_view *out)
{
    const struct starstruck_update_placeholder *p =
        (const struct starstruck_update_placeholder *)context;
    const volatile uint8_t *from = (const volatile uint8_t *)&p->state;
    volatile uint8_t *to = (volatile uint8_t *)out;
    uint32_t i;
    for (i = 0U; i < (uint32_t)sizeof(*out); ++i)
        to[i] = from[i];
    return 1;
}

static uint32_t placeholder_command(void *context, uint32_t command, uint32_t arg)
{
    struct starstruck_update_placeholder *p =
        (struct starstruck_update_placeholder *)context;
    uint8_t value = arg != 0U ? 1U : 0U;
    uint8_t *field;

    switch (command) {
    case STARSTRUCK_UPDATE_SET_AUTO_CHECK:
        field = &p->state.auto_check;
        break;
    case STARSTRUCK_UPDATE_SET_INSTALL_AUTOMATIC:
        field = &p->state.install_automatic;
        break;
    case STARSTRUCK_UPDATE_SET_RECOVERY_POINT:
        field = &p->state.recovery_point;
        break;
    default:
        /* Nothing behind the buttons yet: say so instead of pretending. */
        return STARSTRUCK_UPDATE_ERROR_NOT_CONNECTED;
    }
    if (*field != value) {
        *field = value;
        placeholder_status(&p->state);
        ++p->state.generation;
    }
    return STARSTRUCK_UPDATE_OK;
}

void starstruck_update_placeholder_init(
    struct starstruck_update_placeholder *placeholder,
    struct starstruck_update_backend *backend)
{
    if (placeholder == 0)
        return;
    clear_view(&placeholder->state);
    placeholder->state.generation = 1U;
    placeholder->state.sample_data = 1U;
    /* Defaults from etc/starstruckos/setup-defaults.conf. */
    placeholder->state.auto_check = 0U;
    placeholder->state.install_automatic = 0U;
    placeholder->state.recovery_point = 1U;
    placeholder->state.rollback = STARSTRUCK_UPDATE_ROLLBACK_NO_PREVIOUS;
    placeholder_status(&placeholder->state);
    if (backend != 0) {
        backend->context = placeholder;
        backend->view = placeholder_view;
        backend->command = placeholder_command;
    }
}
