/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @defgroup services_compositor_compositor_display Display flush
 * @ingroup services_compositor
 * @brief Copies the dirty region of the system framebuffer to the display driver.
 * @{
 */

/**
 * @brief Check that the display can show the system framebuffer.
 *
 * Asserts when the display size or format differs from the platform's.
 */
void compositor_display_init(void);
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
//! A button edge postpones an already scheduled low-priority text refinement.
void compositor_display_note_input(void);
//! Flush the current built-in menu selection with the panel's navigation waveform.
void compositor_display_update_menu(void (*complete)(bool success));
#ifdef CONFIG_SHELL
void compositor_display_trace_menu(unsigned requested, unsigned rendered, unsigned row,
                                   unsigned modal, bool submitted);
#endif
#endif

#ifdef CONFIG_SERVICE_BOOT_SPLASH_POWER_OFF
//! Stop further display submissions and ignore completions still queued on KernelMain.
void compositor_display_prepare_shutdown(void);
#endif

#ifdef CONFIG_DISPLAY_DIFF
/**
 * @brief Whether the display animates app frames whose changes are reported, as things stand.
 */
bool compositor_display_diff_wanted(void);

/**
 * @brief Make the system framebuffer free to change without a report.
 *
 * The display may still be reading it for the diffed frames sent last. If so, an update of the
 * frame as it is starts, which ends when the display is done with them.
 *
 * @param complete Called at the end of that update, as for compositor_display_update().
 * @return true if the framebuffer is free now; false if the update started.
 */
bool compositor_display_settle(void (*complete)(bool success));

/**
 * @brief Start reporting the pixels an app frame changes in the system framebuffer.
 *
 * For a frame copied over the previous app frame while the framebuffer still holds it, so that
 * every pixel that turns is seen. The flush that follows tells the display the frame is diffed.
 *
 * @return false if the display takes no report for this frame: skip the calls below.
 */
bool compositor_display_diff_begin(void);

/**
 * @brief Report the changed pixels of a framebuffer row, after copying its new pixels.
 *
 * @param y Framebuffer row.
 * @param x First byte of the row that @p changed covers.
 * @param changed A bit per pixel: 1 where the pixel turned.
 * @param len Bytes in @p changed.
 */
void compositor_display_diff_row(uint16_t y, uint16_t x, const uint8_t *changed, size_t len);

/**
 * @brief End the report: the flush that follows is of a diffed frame.
 */
void compositor_display_diff_end(void);

/**
 * @brief Something else changed the framebuffer since the report: the flush that follows is not
 * of a diffed frame.
 */
void compositor_display_diff_discard(void);
#endif

/**
 * @brief Flush the dirty region of the system framebuffer to the display.
 *
 * Does nothing when the framebuffer is not dirty. On completion the dirty region is reset.
 *
 * @param handle_update_complete_cb Called once the update completes, with whether it reached
 * the panel, or NULL.
 */
void compositor_display_update(void (*handle_update_complete_cb)(bool success));

/**
 * @brief Check whether a display update is in progress.
 *
 * @return true while the display driver is still consuming the framebuffer.
 */
bool compositor_display_update_in_progress(void);

/** @} */
