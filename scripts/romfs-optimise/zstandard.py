"""Pure-Python compatibility shim exposing the `zstandard` subset used by Longshot's
ROMFS/model optimisers on top of Python 3.14+'s standard-library `compression.zstd`.

An older Python has no such module: `pip install zstandard`'s own package takes this file's place there.
"""
try:
    import compression.zstd as _cz
except ImportError:
    import importlib.machinery as _machinery
    import importlib.util as _util
    import os as _os
    import sys as _sys
    _here = _os.path.dirname(_os.path.abspath(__file__))
    _spec = _machinery.PathFinder.find_spec('zstandard', [p for p in _sys.path if _os.path.abspath(p or '.') != _here])
    if not _spec:
        raise ImportError('Python before 3.14 needs: pip install zstandard') from None
    _cz = _util.module_from_spec(_spec)
    _sys.modules[__name__] = _cz   # (what the import gives, once this file has run)
    _spec.loader.exec_module(_cz)

DICT_TYPE_AUTO = 0
DICT_TYPE_RAWCONTENT = 1
DICT_TYPE_FULLDICT = 2

ZstdError = _cz.ZstdError


class ZstdCompressionDict:
    def __init__(self, data, dict_type=DICT_TYPE_AUTO):
        self._data = bytes(data)
        self._dict = _cz.ZstdDict(self._data, is_raw=(dict_type == DICT_TYPE_RAWCONTENT))
        try:
            self._id = self._dict.dict_id
        except Exception:
            self._id = 0

    def dict_id(self):
        return self._id

    def as_bytes(self):
        return self._data


class ZstdDecompressor:
    def __init__(self, dict_data=None, max_window_size=0, **_kw):
        self._d = dict_data._dict if dict_data is not None else None

    def decompress(self, data, max_output_size=0):
        return _cz.decompress(data, zstd_dict=self._d)

    def stream_reader(self, source, read_across_frames=True, **_kw):
        return _cz.ZstdFile(source, mode="rb", zstd_dict=self._d)

    def decompressobj(self, **_kw):
        return _cz.ZstdDecompressor(zstd_dict=self._d)


class ZstdCompressor:
    def __init__(self, level=3, dict_data=None, **_kw):
        self._level = level
        self._d = dict_data._dict if dict_data is not None else None

    def compress(self, data):
        return _cz.compress(data, level=self._level, zstd_dict=self._d)


class _FrameParams:
    def __init__(self, fi):
        self.content_size = fi.decompressed_size if fi.decompressed_size is not None else -1
        self.dict_id = fi.dictionary_id or 0


def get_frame_parameters(data):
    return _FrameParams(_cz.get_frame_info(data))
