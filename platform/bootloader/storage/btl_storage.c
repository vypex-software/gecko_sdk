/***************************************************************************//**
 * @file
 * @brief Storage component for the Gecko Bootloader.
 *******************************************************************************
 * # License
 * <b>Copyright 2021 Silicon Laboratories Inc. www.silabs.com</b>
 *******************************************************************************
 *
 * The licensor of this software is Silicon Laboratories Inc.  Your use of this
 * software is governed by the terms of Silicon Labs Master Software License
 * Agreement (MSLA) available at
 * www.silabs.com/about-us/legal/master-software-license-agreement.  This
 * software is distributed to you in Source Code format and is governed by the
 * sections of the MSLA applicable to Source Code.
 *
 ******************************************************************************/
#include "config/btl_config.h"

#include "api/btl_interface.h"
#include "btl_storage.h"
#ifndef BTL_CONFIG_FILE
#include "btl_storage_slot_cfg.h"
#include "btl_storage_cfg.h"
#endif

#include "core/btl_reset.h"
#include "core/btl_parse.h"
#include "core/btl_bootload.h"
#include "debug/btl_debug.h"

#if defined(CRYPTOACC_PRESENT)
#include "core/btl_util.h"
MISRAC_DISABLE
#include "em_se.h"
MISRAC_ENABLE
#endif

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#endif

// --------------------------------
// Prototypes

static int32_t installImageFromSlot(int32_t slotId);

// --------------------------------
// Function implementations

uint32_t storage_getBaseAddress(void)
{
#ifdef BTL_STORAGE_BASE_ADDRESS
  return BTL_STORAGE_BASE_ADDRESS;
#else
  return 0;
#endif
}

int32_t storage_main(void)
{
#if BTL_STORAGE_BOOTLOAD_LIST_LENGTH == 1
  return installImageFromSlot(0);
#else
  int32_t ret;

  int32_t slotIds[BTL_STORAGE_BOOTLOAD_LIST_LENGTH] = { -1 };

  ret = storage_getBootloadList(slotIds, BTL_STORAGE_BOOTLOAD_LIST_LENGTH);
  if ((ret != BOOTLOADER_OK)
      && (ret != BOOTLOADER_ERROR_BOOTLOAD_LIST_NO_LIST)) {
    BTL_DEBUG_PRINTLN("BI err");
    return ret;
  } else if (ret == BOOTLOADER_ERROR_BOOTLOAD_LIST_NO_LIST) {
    // Try to bootload in an sequential order
    for (uint8_t i = 0; i < BTL_STORAGE_BOOTLOAD_LIST_LENGTH; i++) {
      slotIds[i] = i;
    }
  }

  // Attempt to bootload given images in sequence
  for (size_t id = 0; id < BTL_STORAGE_BOOTLOAD_LIST_LENGTH; id++) {
    if (slotIds[id] == -1) {
      // Invalid slot ID; try the next one
      continue;
    }

    ret = installImageFromSlot(slotIds[id]);
    if (ret == BOOTLOADER_OK) {
      break;
    }
  }

  return ret;
#endif
}

// Vypex Change Start: Clear a full version store before an application install.
#if defined(BOOTLOADER_ROLLBACK_PROTECTION) && (BOOTLOADER_ROLLBACK_PROTECTION == 1) \
  && ((defined(BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL)                         \
       && (BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL == 1))                       \
      || (defined(BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE)                   \
          && (BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE == 1)))
#include "core/flash/btl_internal_flash.h"

#if defined(BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE) \
  && (BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE == 1)
// A failed install after a clear moves on to the next slot, which could hold an
// application below the cleared floor.
#if (BTL_STORAGE_BOOTLOAD_LIST_LENGTH > 1)
#error "BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE supports a single storage slot only"
#endif
// A reset magic cut short is neither erased nor valid, so only the foreign-data
// erase at boot recovers the store from it.
#if !defined(BOOTLOADER_ROLLBACK_PROTECTION_ERASE_FOREIGN_DATA) \
  || (BOOTLOADER_ROLLBACK_PROTECTION_ERASE_FOREIGN_DATA != 1)
#error "BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE needs BOOTLOADER_ROLLBACK_PROTECTION_ERASE_FOREIGN_DATA"
#endif
#endif

/***************************************************************************//**
 * Clear a full application version store so an application at or above the
 * stored floor can be installed, as a bootloader upgrade would have.
 *
 * The highest stored version is written back as the first entry straight
 * after the erase, so the floor holds until the installed application's
 * version is stored at its first boot. The reset magic is written before the
 * erase, so a clear cut short by a reset is finished by the next boot, which
 * then stores the running application's version.
 *
 * Skipped when the running bootloader extends into the page that holds the
 * store, because erasing that page would erase the bootloader itself.
 *
 * @param[in] appVersion Version of the application about to be installed
 ******************************************************************************/
static void clearFullVersionStore(uint32_t appVersion)
{
  // Only an application that is not below the floor and lacks a free entry.
  if (!bootload_verifyApplicationVersion(appVersion, false)
      || bootload_verifyApplicationVersion(appVersion, true)) {
    return;
  }

  uint32_t *resetMagicPtr =
    bootload_getApplicationVersionStoragePtr(bootload_getApplicationVersionStorageCapacity() + 1UL);
  uint32_t storePage = ((uint32_t)resetMagicPtr / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
  if ((BTL_MAIN_STAGE_BASE + mainBootloaderTable->size) > storePage) {
    BTL_DEBUG_PRINTLN("Version store shares the bootloader page, not cleared");
    return;
  }

  // Every entry of a full store holds a version, so the floor is the largest.
  uint32_t floorVersion = 0UL;
  for (uint32_t i = 0UL; i < bootload_getApplicationVersionStorageCapacity(); i++) {
    uint32_t storedVersion = *bootload_getApplicationVersionStoragePtr(i);
    if (storedVersion > floorVersion) {
      floorVersion = storedVersion;
    }
  }

  BTL_DEBUG_PRINTLN("Version store full, clearing it");
  // A refused commit may already have written the reset magic; program the word only once.
  if (*resetMagicPtr == 0xFFFFFFFFUL) {
    bootload_storeApplicationVersionResetMagic();
  }
  bootload_removeStoredApplicationVersions();

  if (bootload_remainingApplicationUpgrades() == bootload_getApplicationVersionStorageCapacity()) {
    (void)flash_writeBuffer_dma((uint32_t)bootload_getApplicationVersionStoragePtr(0UL),
                                &floorVersion,
                                4UL,
                                SL_GBL_MSC_LDMA_CHANNEL);
  }
}
#endif
// Vypex Change End

// Vypex Change Start: Install the app when a combined GBL's bootloader is refused.
#if defined(BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL) \
  && (BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL == 1)
/***************************************************************************//**
 * Install the application of a combined GBL whose bootloader upgrade was refused.
 *
 * Staging the bootloader overwrites part of the running application, so this is
 * the only way back to a bootable application. The application already passed
 * this bootloader's version-floor check in storage_verifySlot().
 *
 * @param[in] parseContext Parse context of the verified slot
 *
 * @return True if the application was installed and passes the boot check. An
 *         application that does not would be installed again at every reset, so
 *         false lets the reset counter end the retries.
 ******************************************************************************/
static bool installAppAfterBootloaderRefusal(const BootloaderParserContext_t *parseContext)
{
  if (!(parseContext->imageProperties.contents & BTL_IMAGE_CONTENT_APPLICATION)) {
    return false;
  }

  BTL_DEBUG_PRINTLN("Btl upg refused, installing app");

#if defined(BOOTLOADER_ROLLBACK_PROTECTION) && (BOOTLOADER_ROLLBACK_PROTECTION == 1)
  clearFullVersionStore(parseContext->imageProperties.application.version);
#endif

  if (!storage_bootloadApplicationFromSlot(parseContext->slotId,
                                           parseContext->imageProperties.application.version)) {
    BTL_DEBUG_PRINTLN("App upgrade fail");
    return false;
  }

  return bootload_verifyApplication((uint32_t)mainBootloaderTable->startOfAppSpace);
}
#endif
// Vypex Change End

static int32_t installImageFromSlot(int32_t slotId)
{
  BootloaderParserContext_t parseContext;
  int32_t ret;

  BTL_DEBUG_PRINT("Slot: ");
  BTL_DEBUG_PRINT_WORD_HEX(slotId);
  BTL_DEBUG_PRINT_LF();

  // Get info about the image marked for bootloading
  storage_initParseSlot(slotId,
                        &parseContext,
                        sizeof(BootloaderParserContext_t));

  do {
    ret = storage_verifySlot(&parseContext, NULL);
  } while (ret == BOOTLOADER_ERROR_PARSE_CONTINUE);

  if (ret != BOOTLOADER_ERROR_PARSE_SUCCESS) {
    // Image in slot is non-existant or corrupt.
    // Continue to next image
    BTL_DEBUG_PRINTLN("Verify fail");
    return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
  }

#if (_SILICON_LABS_32B_SERIES == 1)
  // The upgrade address can be placed to not overlap with application images on Series-2.
  if ((parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_BOOTLOADER)
      && !(parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_APPLICATION)) {
    BTL_DEBUG_PRINTLN("BL upg with no app");
    return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
  }
#endif

#if defined(SEMAILBOX_PRESENT) || defined(CRYPTOACC_PRESENT)
  if ((parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_SE)
      && bootload_checkSeUpgradeVersion(parseContext.imageProperties.seUpgradeVersion)) {
#if defined(CRYPTOACC_PRESENT)
    // Check whether the SE handled the SE_COMMAND_APPLY_SE_IMAGE command during boot
    // and see if the SE image was corrupted and verification failed.
    // The only reponse message of interest is SE_RESPONSE_INVALID_SIGNATURE.
    // All the other cases, bootloader will try to apply the upgrade image.
    if (SE_readExecutedCommand() == SE_COMMAND_APPLY_SE_IMAGE) {
      SE_Command_t seCommand = SE_COMMAND_DEFAULT(SE_COMMAND_APPLY_SE_IMAGE);
      SE_Response_t response = SE_ackCommand(&seCommand);
      BTL_DEBUG_PRINT("SE response: ");
      BTL_DEBUG_PRINT_WORD_HEX(response);
      BTL_DEBUG_PRINT_LF();
      if (response == SE_RESPONSE_INVALID_SIGNATURE) {
        return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
      }
    }
#endif
    if (storage_upgradeSeFromSlot(parseContext.slotId)) {
      // SE upgrade should be applied
#if defined(BOOTLOADER_SE_UPGRADE_NO_STAGING) \
      && (BOOTLOADER_SE_UPGRADE_NO_STAGING == 1)
      const BootloaderStorageSlot_t storageSlots[] = BTL_STORAGE_SLOTS;
      const uint32_t upgradeAddress = storageSlots[slotId].address
                                      + parseContext.parserContext.offsetOfSeUpgradeTag;
#else
      const uint32_t upgradeAddress = BTL_UPGRADE_LOCATION;
#endif
      if (!bootload_commitSeUpgrade(upgradeAddress)) {
        BTL_DEBUG_PRINTLN("SE upgrade commit fail");
        return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
      }
    } else {
      BTL_DEBUG_PRINTLN("SE upgrade parse fail");
    }
  }
#endif // SEMAILBOX_PRESENT || CRYPTOACC_PRESENT

  if ((parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_BOOTLOADER)) {
    BTL_DEBUG_PRINT("BL upg ");
    BTL_DEBUG_PRINT_WORD_HEX(mainBootloaderTable->header.version);
    BTL_DEBUG_PRINT(" -> ");
    BTL_DEBUG_PRINT_WORD_HEX(parseContext.imageProperties.bootloaderVersion);
    BTL_DEBUG_PRINT_LF();
  }

  if ((parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_BOOTLOADER)
      && (parseContext.imageProperties.bootloaderVersion
          > mainBootloaderTable->header.version)) {
    // This is a bootloader upgrade, and we also have an application
    // available for after the bootloader upgrade is complete
    if (storage_bootloadBootloaderFromSlot(
          parseContext.slotId,
          parseContext.imageProperties.bootloaderVersion)) {
      if (!bootload_commitBootloaderUpgrade(BTL_UPGRADE_LOCATION, parseContext.imageProperties.bootloaderUpgradeSize)) {
        // Bootloader upgrade failed; not a valid image
        BTL_DEBUG_PRINTLN("Btl upgrade commit fail");
      }
    } else {
      // Bootloader upgrade failed; not a valid image
      BTL_DEBUG_PRINTLN("Btl upgrade fail");
    }
    // Vypex Change Start: Install the app when a combined GBL's bootloader is refused.
    // A successful commit resets into the SE and never returns, so this is reached only when the
    // bootloader was refused.
#if defined(BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL) \
    && (BOOTLOADER_INSTALL_APP_ON_BOOTLOADER_REFUSAL == 1)
    if (installAppAfterBootloaderRefusal(&parseContext)) {
      return BOOTLOADER_OK;
    }
#endif
    // Vypex Change End
    return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
  } else {
#if (defined(BOOTLOADER_SE_UPGRADE_NO_STAGING)  \
    && (BOOTLOADER_SE_UPGRADE_NO_STAGING == 0)) \
    || !defined(BOOTLOADER_SE_UPGRADE_NO_STAGING)
    // This should be an application upgrade
    if (!(parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_APPLICATION)) {
      // ...but there is no app in the GBL
      BTL_DEBUG_PRINTLN("No app in slot");
      // Continue to next image
      return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
    }
#endif // BOOTLOADER_SE_UPGRADE_NO_STAGING

    // Vypex Change Start: Clear a full version store before an application install.
    // The slot check accepts an application above the floor without a free version entry, but
    // the install refuses it, so a full store would block every higher application.
#if defined(BOOTLOADER_ROLLBACK_PROTECTION) && (BOOTLOADER_ROLLBACK_PROTECTION == 1) \
    && defined(BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE)                    \
    && (BOOTLOADER_ROLLBACK_PROTECTION_CLEAR_FULL_STORE == 1)
    if (parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_APPLICATION) {
      clearFullVersionStore(parseContext.imageProperties.application.version);
    }
#endif
    // Vypex Change End

    if ((parseContext.imageProperties.contents & BTL_IMAGE_CONTENT_APPLICATION)
        && !storage_bootloadApplicationFromSlot(
          parseContext.slotId,
          parseContext.imageProperties.application.version)) {
      // App upgrade failed.
      BTL_DEBUG_PRINTLN("App upgrade fail");
      // Continue to next image
      return BOOTLOADER_ERROR_STORAGE_BOOTLOAD;
    }
    // Application was updated. Reboot into new image.
  }

  return BOOTLOADER_OK;
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
