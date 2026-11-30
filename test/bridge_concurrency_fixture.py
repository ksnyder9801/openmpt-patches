from pathlib import Path
import configparser, csv, ctypes as C, ctypes.wintypes as W
import json, os, shutil, struct, subprocess, threading, time

root=Path(__file__).resolve().parents[1]
def make_seed():
    header=bytearray(192);header[:4]=b'IMPM';header[4:30]=b'Worker save fixture'.ljust(26,b'\0')
    struct.pack_into('<8H',header,32,1,0,0,0,0x5000,0x214,1,0)
    header[48:54]=bytes((128,48,6,125,128,0));header[60:64]=b'OMPT'
    header[64:128]=bytes([32])*64;header[128:192]=bytes([64])*64
    result=header+b'\xff'
    for i in range(3):
        info=bytearray(128);struct.pack_into('<II',info,0,0x56737450,0x50495242)
        info[32:64]=b'Save State Probe'.ljust(32,b'\0');info[64:128]=b'SaveStateProbe'.ljust(64,b'\0')
        payload=b'fEvNseed'
        extra=b'DWRT'+struct.pack('<f',0.0)+b'PROG'+struct.pack('<i',0)
        body=info+struct.pack('<I',len(payload))+payload+struct.pack('<I',len(extra))+extra
        result+=f'FX{i:02}'.encode()+struct.pack('<I',len(body))+body
    return bytes(result)
U=C.WinDLL('user32',use_last_error=True)
CALLBACK=C.WINFUNCTYPE(W.BOOL,W.HWND,W.LPARAM)
U.EnumWindows.argtypes=[CALLBACK,W.LPARAM]
U.GetWindowThreadProcessId.argtypes=[W.HWND,C.POINTER(W.DWORD)]
U.GetWindowTextW.argtypes=[W.HWND,W.LPWSTR,C.c_int]
U.GetClassNameW.argtypes=[W.HWND,W.LPWSTR,C.c_int]
U.IsWindowEnabled.argtypes=[W.HWND]
U.PostMessageW.argtypes=[W.HWND,W.UINT,W.WPARAM,W.LPARAM]
U.SendMessageTimeoutW.argtypes=[W.HWND,W.UINT,W.WPARAM,W.LPARAM,W.UINT,W.UINT,C.POINTER(C.c_size_t)]
U.SendMessageTimeoutW.restype=C.c_size_t
U.InvalidateRect.argtypes=[W.HWND,C.c_void_p,W.BOOL]
U.GetUpdateRect.argtypes=[W.HWND,C.c_void_p,W.BOOL]
U.SetWindowPos.argtypes=[W.HWND,W.HWND,C.c_int,C.c_int,C.c_int,C.c_int,W.UINT]
def windows(pid):
    found=[]
    @CALLBACK
    def enum(h,_):
        owner=W.DWORD();U.GetWindowThreadProcessId(h,C.byref(owner))
        if owner.value==pid:
            title=C.create_unicode_buffer(1024);kind=C.create_unicode_buffer(256)
            U.GetWindowTextW(h,title,1024);U.GetClassNameW(h,kind,256)
            found.append((h,title.value,kind.value,bool(U.IsWindowEnabled(h))))
        return True
    U.EnumWindows(enum,0);return found
