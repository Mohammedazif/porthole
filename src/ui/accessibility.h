#ifndef PORTHOLE_UI_ACCESSIBILITY_H
#define PORTHOLE_UI_ACCESSIBILITY_H

#include "ui/workspace.h"

#define PH_ACCESSIBILITY_MAX_CONTROLS (PH_WORKSPACE_MAX_CONTROLS + 24)

typedef struct ph_accessibility ph_accessibility;
typedef bool (*ph_accessibility_action)(void *context, const ph_workspace_control *control,
                                        bool focus_only, const char *value);

#if defined(_WIN32) || defined(PH_HAVE_ATK)
ph_accessibility *ph_accessibility_attach(SDL_Window *window, ph_accessibility_action run_action,
                                          void *context);
void ph_accessibility_update(ph_accessibility *access, const ph_workspace_control *controls, int count);
void ph_accessibility_detach(ph_accessibility *access);
#endif

#ifdef PH_HAVE_ATK
void ph_accessibility_pump(ph_accessibility *access);
#endif

#endif
