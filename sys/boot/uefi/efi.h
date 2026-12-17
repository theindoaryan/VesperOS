// SPDX-License-Identifier: BSD-3-Clause
// the small part of the UEFI specification VesperBoot uses (x86_64, built with -mabi=ms so every function here is ms_abi)
#ifndef VESPERBOOT_EFI_H
#define VESPERBOOT_EFI_H
#include "../../include/types.h"

typedef u64 EFI_STATUS;
typedef void *EFI_HANDLE;
typedef u64 UINTN;
typedef u16 CHAR16;
#define EFI_SUCCESS 0ull
#define EFI_ERR(x) (0x8000000000000000ull | (x))
#define EFI_BUFFER_TOO_SMALL EFI_ERR(5)
#define EFI_INVALID_PARAMETER EFI_ERR(2)

typedef struct { u32 a; u16 b, c; u8 d[8]; } EFI_GUID;
typedef struct { u64 sig; u32 rev, size, crc, res; } EFI_TABLE_HEADER;

typedef struct { u16 ScanCode; CHAR16 UnicodeChar; } EFI_INPUT_KEY;
typedef struct EFI_SIMPLE_TEXT_INPUT { void *Reset; EFI_STATUS (*ReadKeyStroke)(struct EFI_SIMPLE_TEXT_INPUT *, EFI_INPUT_KEY *); void *WaitForKey; } EFI_SIMPLE_TEXT_INPUT;
typedef struct EFI_SIMPLE_TEXT_OUTPUT {
    void *Reset;
    EFI_STATUS (*OutputString)(struct EFI_SIMPLE_TEXT_OUTPUT *, const CHAR16 *);
    void *TestString, *QueryMode, *SetMode;
    EFI_STATUS (*SetAttribute)(struct EFI_SIMPLE_TEXT_OUTPUT *, UINTN);
    EFI_STATUS (*ClearScreen)(struct EFI_SIMPLE_TEXT_OUTPUT *);
    EFI_STATUS (*SetCursorPosition)(struct EFI_SIMPLE_TEXT_OUTPUT *, UINTN, UINTN);
    EFI_STATUS (*EnableCursor)(struct EFI_SIMPLE_TEXT_OUTPUT *, u8);
    void *Mode;
} EFI_SIMPLE_TEXT_OUTPUT;

typedef struct { u32 Type, Pad; u64 PhysicalStart, VirtualStart, NumberOfPages, Attribute; } EFI_MEMORY_DESCRIPTOR;
#define EfiLoaderCode 1
#define EfiLoaderData 2
#define AllocateAnyPages 0
#define AllocateMaxAddress 1
#define AllocateAddress 2

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void *RaiseTPL, *RestoreTPL;
    EFI_STATUS (*AllocatePages)(u32 type, u32 memtype, UINTN pages, u64 *addr);
    EFI_STATUS (*FreePages)(u64 addr, UINTN pages);
    EFI_STATUS (*GetMemoryMap)(UINTN *size, EFI_MEMORY_DESCRIPTOR *map, UINTN *key, UINTN *dsize, u32 *dver);
    void *AllocatePool, *FreePool;
    void *CreateEvent, *SetTimer, *WaitForEvent, *SignalEvent, *CloseEvent, *CheckEvent;
    void *InstallProtocolInterface, *ReinstallProtocolInterface, *UninstallProtocolInterface;
    EFI_STATUS (*HandleProtocol)(EFI_HANDLE, const EFI_GUID *, void **);
    void *Reserved, *RegisterProtocolNotify, *LocateHandle, *LocateDevicePath, *InstallConfigurationTable;
    void *LoadImage, *StartImage, *Exit, *UnloadImage;
    EFI_STATUS (*ExitBootServices)(EFI_HANDLE, UINTN key);
    void *GetNextMonotonicCount;
    EFI_STATUS (*Stall)(UINTN us);
    EFI_STATUS (*SetWatchdogTimer)(UINTN timeout, u64 code, UINTN datasize, CHAR16 *data);
    void *ConnectController, *DisconnectController, *OpenProtocol, *CloseProtocol, *OpenProtocolInformation, *ProtocolsPerHandle, *LocateHandleBuffer;
    EFI_STATUS (*LocateProtocol)(const EFI_GUID *, void *registration, void **iface);
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void *GetTime, *SetTime, *GetWakeupTime, *SetWakeupTime, *SetVirtualAddressMap, *ConvertPointer, *GetVariable, *GetNextVariableName, *SetVariable, *GetNextHighMonotonicCount;
    void (*ResetSystem)(u32 type, EFI_STATUS status, UINTN size, void *data);
} EFI_RUNTIME_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    CHAR16 *FirmwareVendor; u32 FirmwareRevision, pad;
    EFI_HANDLE ConsoleInHandle; EFI_SIMPLE_TEXT_INPUT *ConIn;
    EFI_HANDLE ConsoleOutHandle; EFI_SIMPLE_TEXT_OUTPUT *ConOut;
    EFI_HANDLE StandardErrorHandle; EFI_SIMPLE_TEXT_OUTPUT *StdErr;
    EFI_RUNTIME_SERVICES *RuntimeServices; EFI_BOOT_SERVICES *BootServices;
    UINTN NumberOfTableEntries; void *ConfigurationTable;
} EFI_SYSTEM_TABLE;

typedef struct { u32 Version, HRes, VRes, PixelFormat; u32 R, G, B, X; u32 PixelsPerScanLine; } EFI_GOP_MODE_INFO;
typedef struct { u32 MaxMode, Mode; EFI_GOP_MODE_INFO *Info; UINTN SizeOfInfo; u64 FrameBufferBase; UINTN FrameBufferSize; } EFI_GOP_MODE;
typedef struct EFI_GOP {
    EFI_STATUS (*QueryMode)(struct EFI_GOP *, u32 mode, UINTN *size, EFI_GOP_MODE_INFO **info);
    EFI_STATUS (*SetMode)(struct EFI_GOP *, u32 mode);
    void *Blt;
    EFI_GOP_MODE *Mode;
} EFI_GOP;

typedef struct {
    u32 Revision; EFI_HANDLE ParentHandle; EFI_SYSTEM_TABLE *SystemTable; EFI_HANDLE DeviceHandle;
} EFI_LOADED_IMAGE;

typedef struct EFI_FILE {
    u64 Revision;
    EFI_STATUS (*Open)(struct EFI_FILE *, struct EFI_FILE **, const CHAR16 *name, u64 mode, u64 attr);
    EFI_STATUS (*Close)(struct EFI_FILE *);
    void *Delete;
    EFI_STATUS (*Read)(struct EFI_FILE *, UINTN *size, void *buf);
    void *Write;
    EFI_STATUS (*GetPosition)(struct EFI_FILE *, u64 *);
    EFI_STATUS (*SetPosition)(struct EFI_FILE *, u64);
} EFI_FILE;
typedef struct EFI_SFS { u64 Revision; EFI_STATUS (*OpenVolume)(struct EFI_SFS *, EFI_FILE **); } EFI_SFS;
#endif
