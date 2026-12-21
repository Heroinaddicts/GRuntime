#import <Metal/Metal.h>
#include <iostream>

// Match the DXGI benchmark diagnostics. This lists available devices, not
// necessarily the adapter selected by the graphics backend.
void DescribeVegetationMetalAdapters() {
    @autoreleasepool {
        NSUInteger index = 0;
        for (id<MTLDevice> device in MTLCopyAllDevices())
            std::cout << " metal_adapter[" << index++ << "]=" << device.name.UTF8String;
    }
}
