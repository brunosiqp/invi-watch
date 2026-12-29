"""A rede Wi-Fi em que este computador está, com a senha que o Windows já guarda.

Serve para passar a rede ao relógio com um clique (watch_app.py). A senha vai do Windows para o relógio e
não é mostrada nem guardada em lugar nenhum.
"""

import ctypes
import sys
import xml.etree.ElementTree as ET
from ctypes import wintypes


class WifiError(Exception):
    pass


def read_profile(xml):
    """O perfil do Windows (XML) -> senha; "" se a rede é aberta."""
    root = ET.fromstring(xml)
    space = root.tag.partition("}")[0] + "}"
    security = root.find(f".//{space}security")
    auth = security.findtext(f"{space}authEncryption/{space}authentication", "") if security is not None else ""
    if auth == "open":
        return ""
    if auth not in ("WPAPSK", "WPA2PSK", "WPA3SAE"):
        raise WifiError(f"esta rede pede usuário ou certificado ({auth}), e o relógio só entra em redes com senha")
    key = security.find(f"{space}sharedKey")
    if key is None or key.findtext(f"{space}protected") != "false" or not key.findtext(f"{space}keyMaterial"):
        raise WifiError("o Windows não liberou a senha desta rede. Escolha a rede na lista e digite a senha.")
    return key.findtext(f"{space}keyMaterial")


class _Guid(ctypes.Structure):
    _fields_ = [("a", wintypes.DWORD), ("b", wintypes.WORD), ("c", wintypes.WORD), ("d", ctypes.c_ubyte * 8)]


class _Interface(ctypes.Structure):
    _fields_ = [("guid", _Guid), ("description", wintypes.WCHAR * 256), ("state", wintypes.DWORD)]


class _Interfaces(ctypes.Structure):
    _fields_ = [("count", wintypes.DWORD), ("index", wintypes.DWORD), ("items", _Interface * 1)]


class _Connection(ctypes.Structure):  # o começo de WLAN_CONNECTION_ATTRIBUTES
    _fields_ = [("state", wintypes.DWORD), ("mode", wintypes.DWORD), ("profile", wintypes.WCHAR * 256),
                ("ssid_length", wintypes.DWORD), ("ssid", ctypes.c_ubyte * 32)]


def current():
    """(nome da rede, senha) da conexão atual deste computador."""
    if sys.platform != "win32":
        raise WifiError("isto só funciona no Windows")
    api, pointer = ctypes.WinDLL("wlanapi"), ctypes.c_void_p
    for name, kinds in (("WlanOpenHandle", (wintypes.DWORD, pointer, pointer, pointer)),
                        ("WlanCloseHandle", (wintypes.HANDLE, pointer)),
                        ("WlanEnumInterfaces", (wintypes.HANDLE, pointer, pointer)),
                        ("WlanQueryInterface", (wintypes.HANDLE, pointer, wintypes.DWORD, pointer, pointer, pointer, pointer)),
                        ("WlanGetProfile", (wintypes.HANDLE, pointer, wintypes.LPCWSTR, pointer, pointer, pointer, pointer)),
                        ("WlanFreeMemory", (pointer,))):
        getattr(api, name).argtypes = kinds
    handle, version = wintypes.HANDLE(), wintypes.DWORD()
    if api.WlanOpenHandle(2, None, ctypes.byref(version), ctypes.byref(handle)):
        raise WifiError("o Wi-Fi deste computador está desligado")
    found = ctypes.POINTER(_Interfaces)()
    try:
        if api.WlanEnumInterfaces(handle, None, ctypes.byref(found)):
            raise WifiError("não encontrei o Wi-Fi deste computador")
        items = ctypes.cast(found.contents.items, ctypes.POINTER(_Interface))
        for i in range(found.contents.count):
            link, size = ctypes.POINTER(_Connection)(), wintypes.DWORD()
            guid = ctypes.byref(items[i].guid)
            if items[i].state != 1 or api.WlanQueryInterface(handle, guid, 7, None, ctypes.byref(size), ctypes.byref(link), None):
                continue
            name, profile = bytes(link.contents.ssid[:link.contents.ssid_length]).decode("utf-8", "replace"), link.contents.profile
            api.WlanFreeMemory(link)
            text, flags = wintypes.LPWSTR(), wintypes.DWORD(4)  # 4 = pede a senha legível
            if api.WlanGetProfile(handle, guid, profile, None, ctypes.byref(text), ctypes.byref(flags), None):
                raise WifiError(f"o Windows não abriu o perfil da rede {name}")
            try:
                return name, read_profile(text.value)
            finally:
                api.WlanFreeMemory(text)
        raise WifiError("este computador não está em nenhuma rede Wi-Fi")
    finally:
        if found:
            api.WlanFreeMemory(found)
        api.WlanCloseHandle(handle, None)
