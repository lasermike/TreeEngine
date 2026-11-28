//--------------------------------------------------------------------------------------
// GlobalRootSignature.hlsl
//
// The Global Root Signature for our Raytracing Pipeline State Object
//
// Advanced Technology Group (ATG)
// Copyright (C) Microsoft Corporation. All rights reserved.
//--------------------------------------------------------------------------------------

#define GlobalRootSignature  "RootFlags(0), SRV(t0), RootConstants(b0, num32bitconstants=8), DescriptorTable(UAV(u0)), CBV(b1), CBV(b2), SRV(t1), SRV(t2), SRV(t3), SRV(t4), SRV(t5), SRV(t6), SRV(t7), SRV(t8), DescriptorTable(SRV(t0, space=1, numDescriptors=64)), DescriptorTable(SRV(t41)), DescriptorTable(SRV(t42, numDescriptors=2)), SRV(t44), StaticSampler(s0, filter=FILTER_MIN_MAG_MIP_LINEAR), StaticSampler(s1, filter=FILTER_MIN_MAG_MIP_LINEAR, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP, addressW=TEXTURE_ADDRESS_CLAMP)"
