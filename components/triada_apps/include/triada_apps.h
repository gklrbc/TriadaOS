#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Register the real application screens with triada_ui (overrides the
 * built-in placeholder pages). Call once before triada_ui_create(). */
void triada_apps_register(void);

#ifdef __cplusplus
}
#endif
