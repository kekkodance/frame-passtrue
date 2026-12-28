"""Assemble small, independent SPIR-V inputs for CI hosts without SteamVR."""
from pathlib import Path
import subprocess
import sys


HEADER = """
OpCapability Shader
OpCapability ImageQuery
%ext = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main"
OpExecutionMode %main OriginUpperLeft
OpDecorate %params Block
OpMemberDecorate %params 0 Offset 0
OpMemberDecorate %params 1 Offset 16
OpMemberDecorate %params 2 Offset 32
OpDecorate %tex Binding 4
OpDecorate %size Binding 5
OpDecorate %key Binding 6
OpDecorate %other Binding 9
OpDecorate %sam Binding 25
OpDecorate %tex DescriptorSet 0
OpDecorate %size DescriptorSet 0
OpDecorate %key DescriptorSet 0
OpDecorate %other DescriptorSet 0
OpDecorate %sam DescriptorSet 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%bool = OpTypeBool
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%uint2 = OpTypeVector %uint 2
%f = OpTypeFloat 32
%v2 = OpTypeVector %f 2
%v3 = OpTypeVector %f 3
%v4 = OpTypeVector %f 4
%mat = OpTypeMatrix %v3 3
%params = OpTypeStruct %v4 %v4 %v4
%block = OpTypePointer Uniform %params
%field = OpTypePointer Uniform %v4
%image = OpTypeImage %f 2D 0 0 0 1 Unknown
%sampler = OpTypeSampler
%sampled = OpTypeSampledImage %image
%pi = OpTypePointer UniformConstant %image
%ps = OpTypePointer UniformConstant %sampler
%tex = OpVariable %pi UniformConstant
%size = OpVariable %block Uniform
%key = OpVariable %block Uniform
%other = OpVariable %block Uniform
%sam = OpVariable %ps UniformConstant
%i0 = OpConstant %int 0
%i2 = OpConstant %int 2
%zero = OpConstant %f 0
%one = OpConstant %f 1
%bias = OpConstant %f 0.501960814
%gu = OpConstant %f -0.1873
%bu = OpConstant %f 1.8556
%rv = OpConstant %f 1.5748
%gv = OpConstant %f -0.4681
%y = OpConstantComposite %v3 %one %one %one
%u = OpConstantComposite %v3 %zero %gu %bu
%v = OpConstantComposite %v3 %rv %gv %zero
%bt709 = OpConstantComposite %mat %y %u %v
%offset = OpConstantComposite %v3 %zero %bias %bias
%uv = OpConstantComposite %v2 %zero %zero
%main = OpFunction %void None %fn
%entry = OpLabel
%img = OpLoad %image %tex
%s = OpLoad %sampler %sam
"""


def site(n, sharp=False):
    # Sharpening samples before the switch and merges a boolean. Distortion
    # samples inside the switch and merges a color. Each site has fresh IDs.
    sample = f"""
%pair{n} = OpSampledImage %sampled %img %s
%raw{n} = OpImageSampleExplicitLod %v4 %pair{n} %uv Lod %zero
"""
    convert = f"""
%yuv{n} = OpVectorShuffle %v3 %raw{n} %raw{n} 1 2 0
%center{n} = OpFSub %v3 %yuv{n} %offset
%rgb{n} = OpMatrixTimesVector %v3 %bt709 %center{n}
"""
    kind, value = ("%bool", f"%off{n}") if sharp else ("%v4", f"%raw{n}")
    return f"""
{sample if sharp else ''}
OpSelectionMerge %end{n} None
OpSwitch %i0 %body{n}
%body{n} = OpLabel
{'' if sharp else sample + convert}
%ptr{n} = OpAccessChain %field %key %i0
%color{n} = OpLoad %v4 %ptr{n}
%dot{n} = OpDot %f %color{n} %color{n}
%off{n} = OpFOrdEqual %bool %dot{n} %zero
OpSelectionMerge %active{n} None
OpBranchConditional %off{n} %skip{n} %active{n}
%skip{n} = OpLabel
OpBranch %end{n}
%active{n} = OpLabel
{convert if sharp else ''}
OpBranch %end{n}
%end{n} = OpLabel
%result{n} = OpPhi {kind} {value} %skip{n} {value} %active{n}
"""


def discard_if(condition, label):
    return f"""
OpSelectionMerge %continue{label} None
OpBranchConditional {condition} %discard{label} %continue{label}
%discard{label} = OpLabel
OpKill
%continue{label} = OpLabel
"""


if __name__ == "__main__":
    out = Path(sys.argv[1])
    out.mkdir()
    for name, body in {
        "distort_ps_achromatic_se2_ck": site(0) + site(1),
        "distort_ps_achromatic_se2_ck_dr": site(0) + """
%alpha = OpCompositeExtract %f %result0 3
%empty = OpFOrdEqual %bool %alpha %zero
""" + discard_if("%empty", 0) + site(1),
        "fsharp_vr_se2_ck_ps": "".join(
            site(i, sharp=True) + (discard_if(f"%result{i}", i) if i in (0, 8, 16) else "")
            for i in range(17)),
        "distort_ps_achromatic_se2": "",
    }.items():
        path = out / (name + ".spv")
        code = HEADER + body + "OpReturn\nOpFunctionEnd\n"
        # Older SPIRV-Tools builds require an explicit input filename.
        source = path.with_suffix(".spvasm")
        source.write_text(code, encoding="ascii")
        subprocess.run(["spirv-as", "--target-env", "spv1.0", "-o", path, source],
                       check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.3", path], check=True)
