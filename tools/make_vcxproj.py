#!/usr/bin/env python3
"""Write XenonHearth.vcxproj and .filters. Run it after adding or removing source files.

    python tools/make_vcxproj.py
"""
import glob, os
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
GUID = '{6B1C2C2E-2D0B-4E52-9C1B-584807CC0001}'

core = [f for f in sorted(glob.glob('src/core/**/*.c', recursive=True)) if not f.endswith('m68kfpu.c')]   # m68kcpu.c includes that one
host = sorted(glob.glob('src/host/*.cpp'))
gen = ['gen/native_%02d.c' % i for i in range(48)] + ['gen/native_table.c', 'gen/dsp_fx.c']
heads = sorted(glob.glob('src/**/*.h', recursive=True))
other = ['README.md', 'LICENSE', 'title/title.json', 'title/xex.xml'] + sorted(glob.glob('src/shaders/*.hlsl')) + sorted(glob.glob('tools/*.py'))
w = lambda p: p.replace('\\', '/').replace('/', '\\')


def config(c):
    dbg = c == 'Debug'
    return f'''  <PropertyGroup Condition="'$(Configuration)|$(Platform)'=='{c}|Xbox 360'" Label="Configuration">
    <ConfigurationType>Application</ConfigurationType>
    <PlatformToolset>clang</PlatformToolset>
    <RxdkClangXdkHeaders>true</RxdkClangXdkHeaders>
    <!-- the recompiled game is far too slow without optimisation, in Debug too -->
    <RxdkClangOpt>{'-O1' if dbg else '-O2'}</RxdkClangOpt>
    <!-- The SDK's kernel_import.a and libcompat.a are replaced by lib\\kernel_import.a and
         lib\\rthelpers.a, which tools\\fix_sdk_libs.py makes. -->
    <RxdkClangNoDefaultLibs>true</RxdkClangNoDefaultLibs>
  </PropertyGroup>
'''


proj = f'''<?xml version="1.0" encoding="utf-8"?>
<!-- Written by tools\\make_vcxproj.py. RXDK-360, clang toolset. -->
<Project DefaultTargets="Build" ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup Label="ProjectConfigurations">
    <ProjectConfiguration Include="Debug|Xbox 360"><Configuration>Debug</Configuration><Platform>Xbox 360</Platform></ProjectConfiguration>
    <ProjectConfiguration Include="Release|Xbox 360"><Configuration>Release</Configuration><Platform>Xbox 360</Platform></ProjectConfiguration>
  </ItemGroup>
  <PropertyGroup Label="Globals">
    <ProjectName>XenonHearth</ProjectName>
    <ProjectGuid>{GUID}</ProjectGuid>
    <RootNamespace>XenonHearth</RootNamespace>
    <Keyword>Win32Proj</Keyword>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />
{config('Debug')}{config('Release')}  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.props" />
  <ImportGroup Label="ExtensionSettings" />
  <ImportGroup Label="PropertySheets">
    <Import Project="$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props" Condition="exists('$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props')" Label="LocalAppDataPlatform" />
  </ImportGroup>
  <PropertyGroup Label="UserMacros" />
  <PropertyGroup>
    <OutDir>$(ProjectDir)build\\$(Configuration)\\</OutDir>
    <IntDir>$(ProjectDir)build\\$(Configuration)\\obj\\</IntDir>
    <TargetName>default</TargetName>
    <!-- Platform.props has already worked these two out from the default folders -->
    <OutputFile>$(OutDir)default.exe</OutputFile>
    <ImageXexOutput>$(OutDir)default.xex</ImageXexOutput>
    <RxdkClangLibs>$(RxdkXdkLibDir)\\libcpp.a;$(RxdkXdkLibDir)\\libc.a;$(ProjectDir)lib\\kernel_import.a;$(ProjectDir)lib\\rthelpers.a;$(RxdkXdkLibDir)\\xapilib.a</RxdkClangLibs>
  </PropertyGroup>
  <ItemDefinitionGroup>
    <ClCompile>
      <AdditionalIncludeDirectories>$(ProjectDir)src\\core;$(ProjectDir)src\\core\\musashi;$(ProjectDir)src\\host;$(ProjectDir)gen;%(AdditionalIncludeDirectories)</AdditionalIncludeDirectories>
      <PreprocessorDefinitions>NDEBUG;_XBOX;XBOX;XH_XBOX360;XH_NO_STATS;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <AdditionalOptions>-fno-strict-aliasing -Wno-everything</AdditionalOptions>
      <PrecompiledHeader>NotUsing</PrecompiledHeader>
    </ClCompile>
    <Link>
      <AdditionalDependencies>d3d9.lib;xgraphics.lib;xaudio2.lib;x3daudio.lib;xmcore.lib;xonline.lib</AdditionalDependencies>
    </Link>
    <ImageXex>
      <ConfigurationFile>$(ProjectDir)title\\xex.xml</ConfigurationFile>
      <AdditionalSections>584807CC=$(ProjectDir)title\\XenonHearth.spa</AdditionalSections>
    </ImageXex>
    <Deploy>
      <!-- The SDK copies to a development console after every build. Off: install with
           tools\\make_package.py instead. -->
      <ExcludedFromBuild>true</ExcludedFromBuild>
    </Deploy>
  </ItemDefinitionGroup>
  <ItemGroup>
{''.join(f'    <ClCompile Include="{w(f)}" />{chr(10)}' for f in core + host + gen)}  </ItemGroup>
  <ItemGroup>
{''.join(f'    <ClInclude Include="{w(f)}" />{chr(10)}' for f in heads)}  </ItemGroup>
  <ItemGroup>
{''.join(f'    <None Include="{w(f)}" />{chr(10)}' for f in other)}  </ItemGroup>
  <Target Name="XhCheck" BeforeTargets="ClCompile">
    <Error Condition="!Exists('$(ProjectDir)gen\\native_table.c')" Text="The game has not been prepared. Run: python tools\\prepare_disc.py &quot;path\\to\\your disc.cue&quot;" />
    <Error Condition="!Exists('$(ProjectDir)lib\\kernel_import.a') or !Exists('$(ProjectDir)lib\\rthelpers.a')" Text="Link libraries are missing. Run: python tools\\fix_sdk_libs.py" />
  </Target>
  <Target Name="XhFiles" AfterTargets="Link">
    <ItemGroup>
      <XhMedia Include="$(ProjectDir)media\\border.jpg;$(ProjectDir)media\\logo.png" />
      <XhDisc Include="$(ProjectDir)media\\disc\\*.*" />
    </ItemGroup>
    <Copy SourceFiles="@(XhMedia)" DestinationFolder="$(OutDir)media" SkipUnchangedFiles="true" />
    <Copy SourceFiles="@(XhDisc)" DestinationFolder="$(OutDir)disc" SkipUnchangedFiles="true" UseHardlinksIfPossible="true" />
  </Target>
  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.targets" />
  <!-- Replaces the clang toolset's Link target. That one refers to %(ImageXex.x) and %(Link.x) in one
       task, so MSBuild runs it twice, and the second run can fail ("pack failed") on the files the
       first has just written. Same task and settings here, run once. -->
  <Target Name="Link" DependsOnTargets="ComputeLinkSwitches">
    <ItemGroup><XhObj Include="$(IntDir)*.o" /></ItemGroup>
    <ClangLink ClangPath="$(RxdkClangPath)" LldPath="$(RxdkLldPath)" XexToolPath="$(RxdkXexToolPath)"
        Objects="@(XhObj)" OutputFile="$(ImageXexOutput)" IntDir="$(RxdkClangLinkDir)"
        XdkLibDir="$(RxdkXdkLibDir)" CoffDir="$(RxdkCoffDir)" LibcDir="$(RxdkLibcDir)" BaseAddress="0x82000000"
        ConfigurationFile="$(ProjectDir)title\\xex.xml" AdditionalSections="584807CC=$(ProjectDir)title\\XenonHearth.spa"
        Libraries="$(RxdkClangLibs)" NoDefaultLibs="$(RxdkClangNoDefaultLibs)" KeepElf="$(RxdkClangDebug)"
        AdditionalDependencies="d3d9.lib;xgraphics.lib;xaudio2.lib;x3daudio.lib;xmcore.lib;xonline.lib" />
    <Message Text="$(MSBuildProjectFile) -&gt; $(ImageXexOutput)" Importance="High" />
  </Target>
  <ImportGroup Label="ExtensionTargets" />
</Project>
'''
groups = [('Machine', core), ('Xbox 360', host), ('Recompiled game', gen)]
filt = '''<?xml version="1.0" encoding="utf-8"?>
<Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup>
''' + ''.join(f'    <Filter Include="{n}" />\n' for n in ['Machine', 'Xbox 360', 'Recompiled game', 'Shaders', 'Tools']) + '  </ItemGroup>\n  <ItemGroup>\n'
for n, fs in groups: filt += ''.join(f'    <ClCompile Include="{w(f)}"><Filter>{n}</Filter></ClCompile>\n' for f in fs)
filt += ''.join(f'    <ClInclude Include="{w(f)}"><Filter>{"Xbox 360" if "host" in f else "Machine"}</Filter></ClInclude>\n' for f in heads)
filt += ''.join(f'    <None Include="{w(f)}"><Filter>{"Shaders" if "shaders" in f else "Tools"}</Filter></None>\n' for f in other if '/' in f and not f.startswith('title')) + '  </ItemGroup>\n</Project>\n'
sln = f'''\ufeff
Microsoft Visual Studio Solution File, Format Version 12.00
Project("{{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}}") = "XenonHearth", "XenonHearth.vcxproj", "{GUID}"
EndProject
Global
\tGlobalSection(SolutionConfigurationPlatforms) = preSolution
\t\tDebug|Xbox 360 = Debug|Xbox 360
\t\tRelease|Xbox 360 = Release|Xbox 360
\tEndGlobalSection
\tGlobalSection(ProjectConfigurationPlatforms) = postSolution
''' + ''.join(f'\t\t{GUID}.{c}|Xbox 360.{k} = {c}|Xbox 360\n' for c in ('Debug', 'Release') for k in ('ActiveCfg', 'Build.0')) + '''\tEndGlobalSection
\tGlobalSection(SolutionProperties) = preSolution
\t\tHideSolutionNode = FALSE
\tEndGlobalSection
EndGlobal
'''
for n, t in (('XenonHearth.vcxproj', proj), ('XenonHearth.vcxproj.filters', filt), ('XenonHearth.sln', sln)):
    open(n, 'w', encoding='utf-8', newline='\r\n').write(t)
    print(n)
