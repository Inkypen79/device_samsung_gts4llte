#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

from extract_utils.fixups_blob import (
    blob_fixup,
    blob_fixups_user_type,
)
from extract_utils.fixups_lib import (
    lib_fixups,
    lib_fixups_user_type,
)
from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)

namespace_imports = [
    'device/samsung/gts4llte',
    'hardware/qcom-caf/msm8998',
    'hardware/qcom-caf/wlan',
    'hardware/samsung',
    'vendor/qcom/opensource/commonsys/display',
    'vendor/qcom/opensource/commonsys-intf/display',
    'vendor/qcom/opensource/dataservices',
    'vendor/qcom/opensource/display',
]


def lib_fixup_vendor_suffix(lib: str, partition: str, *args, **kwargs):
    return f'{lib}_{partition}' if partition == 'vendor' else None


lib_fixups: lib_fixups_user_type = {
    **lib_fixups,
    (
    ): lib_fixup_vendor_suffix,
}

blob_fixups: blob_fixups_user_type = {
    ('vendor/bin/wvkprov'): blob_fixup()
        .add_needed('liblog.so'),
    ('vendor/lib/hw/android.hardware.soundtrigger@2.1-impl.so'): blob_fixup()
        .replace_needed('android.hardware.soundtrigger@2.0-core.so', 'android.hardware.soundtrigger@2.0-core-v29.so')
        .add_needed('libsoundtrigger_shim.so'),
    ('vendor/lib/libhifills.so', 'vendor/lib64/libhifills.so'): blob_fixup()
        .add_needed('libdemangle.so')
        .add_needed('libprocessgroup.so'),
    ('vendor/lib64/libIrisService.so'): blob_fixup()
        .remove_needed('libgui.so')
        .remove_needed('libui.so')
        .remove_needed('libbinder.so')
        .remove_needed('libstagefright_foundation.so')
        .remove_needed('libsavscmn.so')
        .remove_needed('libexif.so')
        .remove_needed('libexpat.so')
        .add_needed('libshim_iris.so'),
    ('vendor/lib64/libIrisTlc.so'): blob_fixup()
        .replace_needed('libQSEEComAPI_system.so', 'libQSEEComAPI.so')
        .remove_needed('libbinder.so'),
    ('vendor/lib/libsec-ril.so', 'vendor/lib64/libsec-ril.so'): blob_fixup()
        .replace_needed('libcutils.so', 'libcutils-v29.so')
        .binary_regex_replace(b'data/misc/radio/', b'data/vendor/sec/'),
    ('vendor/lib/libstagefright_omx_vendor.so'): blob_fixup()
        .add_needed('libshim_stagefright_foundation.so'),
    ('vendor/lib/libwvhidl.so',
     'vendor/lib64/hw/gatekeeper.mdfpp.so',
     'vendor/lib64/libkeymaster2_mdfpp.so',
     'vendor/lib64/libkeymaster_helper_vendor.so'): blob_fixup()
        .replace_needed('libcrypto.so', 'libcrypto-v33.so'),
}  # fmt: skip

module = ExtractUtilsModule(
    'gts4llte',
    'samsung',
    blob_fixups=blob_fixups,
    lib_fixups=lib_fixups,
    namespace_imports=namespace_imports,
)

if __name__ == '__main__':
    utils = ExtractUtils.device(module)
    utils.run()
