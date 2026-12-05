"""C1: COM thunk generator argument classification.

An interface out-parameter must be wrapped by the COM proxy, but a plain
double pointer (ID3D11DeviceContext::Map's void **ppData) is data, not a COM
interface. The generator used to classify every `**` argument as
COM_ARG_IFACE_OUT, so the proxy would have tried to QueryInterface a pointer
to mapped texture data.
"""
import os
import sys
import unittest

here = os.path.dirname(__file__)
sys.path.insert(0, os.path.join(here, "..", "tools"))

import gen_com_thunks as gen  # noqa: E402


class ClassifyTest(unittest.TestCase):
    def test_interface_out(self):
        for param in (
            "ID3D11Texture2D **ppTexture2D",
            "IDXGISwapChain **ppSwapChain",
            "ID3D11Resource* *ppResource",
            "ID3DBlob **ppBlob",
        ):
            self.assertEqual(gen.classify_argument(param), gen.K_IFACE_OUT, param)

    def test_data_double_pointer_is_not_an_interface(self):
        for param in (
            "void **ppData",
            "void **ppvObject",
            "UINT **ppSomething",
            "const void **ppData",
        ):
            self.assertNotEqual(gen.classify_argument(param),
                                gen.K_IFACE_OUT, param)

    def test_interface_in_and_strings(self):
        self.assertEqual(gen.classify_argument("ID3D11Resource *pResource"),
                         gen.K_IFACE_IN)
        self.assertEqual(gen.classify_argument("LPCWSTR pFileName"),
                         gen.K_STRING)


class HeaderParseTest(unittest.TestCase):
    def test_map_and_create_texture2d_kinds(self):
        header = """\
typedef struct ID3D11DeviceContextVtbl
{
    void ( STDMETHODCALLTYPE *Map )(
        ID3D11DeviceContext *This,
        ID3D11Resource *pResource,
        UINT Subresource,
        D3D11_MAP MapType,
        UINT MapFlags,
        D3D11_MAPPED_SUBRESOURCE *pMappedResource);
    HRESULT ( STDMETHODCALLTYPE *CreateTexture2D )(
        ID3D11DeviceContext *This,
        const D3D11_TEXTURE2D_DESC *pDesc,
        const D3D11_SUBRESOURCE_DATA *pInitialData,
        ID3D11Texture2D **ppTexture2D);
} ID3D11DeviceContextVtbl;
"""
        import tempfile
        with tempfile.NamedTemporaryFile("w", suffix=".h", delete=False) as handle:
            handle.write(header)
            path = handle.name
        try:
            methods = gen.parse_header(path)
        finally:
            os.unlink(path)
        by_name = {name: kinds for _, name, _, kinds in methods}
        self.assertIn("CreateTexture2D", by_name)
        self.assertEqual(by_name["CreateTexture2D"][-1], gen.K_IFACE_OUT)
        self.assertIn("Map", by_name)
        self.assertNotEqual(by_name["Map"][-1], gen.K_IFACE_OUT,
                            "mapped-data pointer must stay a data out-parameter")


if __name__ == "__main__":
    unittest.main()
