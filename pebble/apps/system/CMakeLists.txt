# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_SHELL_SDK)
  set(source)
  file(GLOB _glob0 CONFIGURE_DEPENDS timeline/*.c)
  list(APPEND source ${_glob0})
  file(GLOB_RECURSE _glob1 CONFIGURE_DEPENDS launcher/default/*.c)
  list(APPEND source ${_glob1})
  list(APPEND source app_fetch_ui.c watchfaces.c)
else()
  file(GLOB_RECURSE source CONFIGURE_DEPENDS *.c)
  if(CONFIG_EINK_NO_HEALTH)
    list(FILTER source EXCLUDE REGEX "/health/|/settings/health[.]c$|/app_glance_workout[.]c$")
    # Sports shares the active view, style and utility code with Workout.
    list(FILTER source EXCLUDE REGEX "/workout/(countdown|data|dialog|summary|workout)[.]c$")
  endif()
  if(CONFIG_EINK_NO_VIBRATION)
    list(FILTER source EXCLUDE REGEX "/settings/(vibe_patterns|speaker_volume_window)[.]c$")
  endif()
  if(NOT CONFIG_PLATFORM_TOUCH)
    # Chat's UI needs touch (its keyboard), see system_app_registry_list.json
    list(FILTER source EXCLUDE REGEX "/chat/")
  endif()
endif()
pbl_library()
pbl_library_sources(${source})
