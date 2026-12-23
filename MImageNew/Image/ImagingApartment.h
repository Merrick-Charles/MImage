#pragma once
#include <objbase.h>
#include <winrt/base.h>

namespace mimage::image {
// WIC interfaces stay inside the job and are released before this apartment.
class ImagingApartment final {
public:
    ImagingApartment() { winrt::check_hresult(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ImagingApartment() { CoUninitialize(); }
    ImagingApartment(const ImagingApartment&) = delete;
    ImagingApartment& operator=(const ImagingApartment&) = delete;
};
}
