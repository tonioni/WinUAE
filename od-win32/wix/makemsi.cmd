
copy d:\amiga\text\winuaechangelog.txt c:\projects\winuae\src\od-win32
copy d:\amiga\text\winuaechangelog.txt c:\projects\winuae\distribution\docs

"C:\Program Files\WiX Toolset v7.0\bin\wix" build -ext WixToolset.UI.wixext -d Platform=x86 -d winuae.ProjectDir=. -d TargetName=winuae -d winuae.TargetPath=d:\amiga\winuae.exe -out bin\InstallWinUAE%1.msi -arch x86 Product.wxs
"C:\Program Files\WiX Toolset v7.0\bin\wix" build -ext WixToolset.UI.wixext -d Platform=x64 -d winuae.ProjectDir=. -d TargetName=winuae64 -d winuae.TargetPath=d:\amiga\winuae64.exe -out bin\InstallWinUAE%1_x64.msi -arch x64 Product.wxs 
"C:\Program Files\WiX Toolset v7.0\bin\wix" build -ext WixToolset.UI.wixext -d Platform=Arm64 -d winuae.ProjectDir=. -d TargetName=winuaearm64 -d winuae.TargetPath=d:\amiga\winuaearm64.exe -out bin\InstallWinUAE%1_arm64.msi -arch arm64 Product.wxs 