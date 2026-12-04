/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.samsung.hardware.camera.iris;

@VintfStability
oneway interface IIrisCameraCallback {
    /**
     * One IR frame. fd is a secure dma-buf (Y8, sensor 2400x2400) that the
     * camera HAL reuses shortly after delivery, so hand it to the TA at once
     * and do not keep it. sequence counts delivered frames from 0 per open().
     */
    void onFrame(in ParcelFileDescriptor fd, long sequence);

    /** Streaming stopped because of an error (IIrisCamera.ERROR_*). */
    void onError(int error);
}
