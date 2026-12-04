/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.samsung.hardware.camera.iris;

import vendor.samsung.hardware.camera.iris.IIrisCameraCallback;

/**
 * The hidden Samsung IR camera (camera id 90), opened through the legacy
 * HAL1 interface of camera.msm8998.so. Frames are secure dma-bufs that only
 * the sec_iris TA can read; they are forwarded as file descriptors.
 *
 * Only one client at a time. The camera is closed automatically if the
 * client dies or after a safety timeout (the IR LED is on while open).
 */
@VintfStability
interface IIrisCamera {
    /** Camera could not be opened or configured. */
    const int ERROR_CAMERA = 1;
    /** The HAL reported CAMERA_MSG_ERROR while streaming. */
    const int ERROR_STREAM = 2;
    /** Closed by the provider after MAX_OPEN_SECONDS. */
    const int ERROR_TIMEOUT = 3;
    /** Another client already has the camera open. */
    const int ERROR_BUSY = 4;

    const int MAX_OPEN_SECONDS = 20;

    /**
     * Opens camera 90, applies the iris configuration (shot-mode=39,
     * no-display-mode=1) plus extraParams ("key=value;..." or empty) and
     * starts streaming. Frames arrive on the callback until close().
     * Throws a service-specific error (ERROR_*) on failure.
     */
    void open(in IIrisCameraCallback callback, in String extraParams);

    /** Stops streaming and closes the camera. Safe to call when not open. */
    void close();

    /**
     * Applies "key=value;key=value" camera parameters while streaming, e.g.
     * the iris matcher's exposure feedback: gain, shutterspeed, dac,
     * pulse-width, pulse-delay.
     */
    void setParameters(in String params);

    /** Current camera parameters as a flattened string ("" when closed). */
    String getParameters();
}
