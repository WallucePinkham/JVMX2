#include <winsock2.h>
#include <ws2tcpip.h>

// windows.h should be below the networking headers to avoid compiler errors
#include <windows.h>
#include <Shlwapi.h>
#include <sstream>
#include <vector>

#include "JavaNativeInterfaceLibrary.h"

#include "CharacterCoversionFailedException.h"
#include "InternalErrorException.h"

#include "OperatingSystemWindows.h"


#pragma pack(push,8)  
typedef struct tagTHREADNAME_INFO
{
  DWORD dwType; // Must be 0x1000.  
  LPCSTR szName; // Pointer to name (in user addr space).  
  DWORD dwThreadID; // Thread ID (-1=caller thread).  
  DWORD dwFlags; // Reserved for future use, must be zero.  
} THREADNAME_INFO;
#pragma pack(pop)  

const int c_CouldNotDetermineBufferLength = 0xFFFD;
const DWORD MS_VC_EXCEPTION = 0x406D1388;

namespace
{
  OSVERSIONINFOA GetWindowsVersionInformation()
  {
    OSVERSIONINFOA versionInformation = {};
    versionInformation.dwOSVersionInfoSize = sizeof( versionInformation );
    if ( !GetVersionExA( &versionInformation ) )
    {
      throw InternalErrorException( "OperatingSystemWindows::GetWindowsVersionInformation - Could not get OS version.", GetLastError() );
    }

    return versionInformation;
  }

  std::string GetEnvironmentValue( const char *pName )
  {
    DWORD length = GetEnvironmentVariableA( pName, nullptr, 0 );
    if ( 0 == length )
    {
      std::string message = std::string( "OperatingSystemWindows - Could not get environment variable " ) + pName + ".";
      throw InternalErrorException( message.c_str(), GetLastError() );
    }

    std::vector<char> value( length );
    DWORD copiedLength = GetEnvironmentVariableA( pName, value.data(), length );
    if ( 0 == copiedLength || copiedLength >= length )
    {
      std::string message = std::string( "OperatingSystemWindows - Could not read environment variable " ) + pName + ".";
      throw InternalErrorException( message.c_str(), GetLastError() );
    }

    return std::string( value.data(), copiedLength );
  }

  std::string FormatWindowsVersion( const OSVERSIONINFOA &versionInformation )
  {
    std::ostringstream version;
    version << versionInformation.dwMajorVersion << "." << versionInformation.dwMinorVersion << "." << versionInformation.dwBuildNumber;
    return version.str();
  }
}

OperatingSystemWindows::OperatingSystemWindows()
{}

OperatingSystemWindows::~OperatingSystemWindows()
{}

std::wstring OperatingSystemWindows::ConvertCharToWChar( const std::string &input )
{
  std::wstring result;
  int bytesRequired = MultiByteToWideChar( CP_UTF8, 0, input.c_str(), -1, NULL, 0 );

  if ( c_CouldNotDetermineBufferLength == bytesRequired )
  {
    throw CharacterCoversionFailedException( JVMX_FUNCTION_MESSAGE( " - Could not get buffer length." ), bytesRequired );
  }

  WCHAR *pBuffer = nullptr;

  try
  {
    pBuffer = new WCHAR[ bytesRequired ];

    int conversionResult = MultiByteToWideChar( CP_UTF8, 0, input.c_str(), -1, pBuffer, bytesRequired );
    if ( 0 == conversionResult )
    {
      throw CharacterCoversionFailedException( JVMX_FUNCTION_MESSAGE( " - Conversion failed." ), GetLastError() );
    }
  }
  catch ( ... )
  {
    delete[] pBuffer;
    throw;
  }

  result.assign( pBuffer );
  delete[] pBuffer;

  return result;
}

std::string OperatingSystemWindows::ConvertCharToUTF8( const std::string &input )
{
  return input;
}

std::string OperatingSystemWindows::ConvertWCharToUTF8( const std::wstring &input )
{
  std::string mbResult;

  int bytesRequired = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, input.c_str(), -1, NULL, 0, NULL, NULL );

  if ( c_CouldNotDetermineBufferLength == bytesRequired )
  {
    throw CharacterCoversionFailedException( JVMX_FUNCTION_MESSAGE( " - Could not get buffer length." ), bytesRequired );
  }

  CHAR *pBuffer = nullptr;

  try
  {
    pBuffer = new CHAR[ bytesRequired ];

    int conversionResult = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, input.c_str(), -1, pBuffer, bytesRequired, NULL, NULL );
    if ( 0 == conversionResult )
    {
      throw CharacterCoversionFailedException( JVMX_FUNCTION_MESSAGE( " - Conversion failed." ), GetLastError() );
    }
  }
  catch ( ... )
  {
    delete[] pBuffer;
    throw;
  }

  mbResult.assign( pBuffer );
  delete[] pBuffer;

  return mbResult;
}

bool OperatingSystemWindows::IsDirectory( const JVMX_ANSI_CHAR_TYPE *pFunctionName )
{
  DWORD dwAttributes = GetFileAttributesA( pFunctionName );
  if ( INVALID_FILE_ATTRIBUTES != dwAttributes &&
    (dwAttributes & FILE_ATTRIBUTE_DIRECTORY) )
  {
    return true;
  }

  return false;
} 

void *OperatingSystemWindows::FindFunction( const JavaNativeInterfaceLibrary &lib, const JVMX_ANSI_CHAR_TYPE *pFunctionName )
{
  void *pResult = GetProcAddress( lib.m_ModuleHandle, pFunctionName );

#ifdef _DEBUG
  if ( NULL == pResult )
  {
    DWORD err = GetLastError();
    return nullptr;
  }
#endif // _DEBUG


  return pResult;
}

std::shared_ptr<JavaNativeInterfaceLibrary> OperatingSystemWindows::LoadOsLibrary( const JVMX_ANSI_CHAR_TYPE *pLibraryName )
{
  HMODULE hResult = LoadLibraryA( pLibraryName );
#ifdef _DEBUG
  if ( NULL == hResult )
  {
    DWORD err = GetLastError();
    return nullptr;
  }
#endif // _DEBUG

//  JavaNativeInterfaceLibrary lib;
 
  
  auto pLib =   std::make_shared<JavaNativeInterfaceLibrary>();
  pLib->m_ModuleHandle = hResult;

  return pLib;
}

void OperatingSystemWindows::SuspendThread( std::thread::native_handle_type threadHandle )
{
  ::SuspendThread( reinterpret_cast<HANDLE>(threadHandle) );
}

void OperatingSystemWindows::ResumeThread( std::thread::native_handle_type threadHandle )
{
  ::ResumeThread( reinterpret_cast<HANDLE>(threadHandle) );
}

std::string OperatingSystemWindows::MapLibraryName( const std::string &shortName )
{
  return shortName + ".dll";
}

void OperatingSystemWindows::SetThreadName( const char *pName )
{
  THREADNAME_INFO info;
  info.dwType = 0x1000;
  info.szName = pName;
  info.dwThreadID = GetCurrentThreadId();
  info.dwFlags = 0;
#pragma warning(push)  
#pragma warning(disable: 6320 6322)
  __try
  {
    RaiseException( MS_VC_EXCEPTION, 0, sizeof( info ) / sizeof( ULONG_PTR ), (ULONG_PTR*)&info );
  }
  __except ( EXCEPTION_EXECUTE_HANDLER )
  {}
#pragma warning(pop)    
}

intptr_t OperatingSystemWindows::GetProcessID()
{
  return static_cast<intptr_t>( ::GetCurrentProcessId() );
}

std::string OperatingSystemWindows::GetHostName()
{
  char pBuffer[ MAX_COMPUTERNAME_LENGTH + 1 ] = { 0 };
  DWORD length = MAX_COMPUTERNAME_LENGTH + 1;

  if ( !GetComputerNameA( pBuffer, &length ) )
  {
    throw InternalErrorException( JVMX_FUNCTION_MESSAGE( " - Could not get host name. " ) );
  }

  return std::string(pBuffer);
}

std::string OperatingSystemWindows::GetOsName()
{
  OSVERSIONINFOA versionInformation = GetWindowsVersionInformation();
  if ( 10 == versionInformation.dwMajorVersion )
  {
    return "Windows 10";
  }
  if ( 6 == versionInformation.dwMajorVersion && 3 == versionInformation.dwMinorVersion )
  {
    return "Windows 8.1";
  }
  if ( 6 == versionInformation.dwMajorVersion && 2 == versionInformation.dwMinorVersion )
  {
    return "Windows 8";
  }
  if ( 6 == versionInformation.dwMajorVersion && 1 == versionInformation.dwMinorVersion )
  {
    return "Windows 7";
  }

  return "Windows";
}

std::string OperatingSystemWindows::GetOsArchitecture()
{
  SYSTEM_INFO systemInformation;
  GetSystemInfo( &systemInformation );
  if ( PROCESSOR_ARCHITECTURE_AMD64 == systemInformation.wProcessorArchitecture )
  {
    return "amd64";
  }
  if ( PROCESSOR_ARCHITECTURE_INTEL == systemInformation.wProcessorArchitecture )
  {
    return "x86";
  }

  std::ostringstream architecture;
  architecture << systemInformation.wProcessorArchitecture;
  return architecture.str();
}

std::string OperatingSystemWindows::GetOsVersion()
{
  return FormatWindowsVersion( GetWindowsVersionInformation() );
}

std::string OperatingSystemWindows::GetTemporaryDirectory()
{
  std::vector<char> directory( MAX_PATH + 1 );
  DWORD length = GetTempPathA( static_cast<DWORD>( directory.size() ), directory.data() );
  if ( 0 == length )
  {
    throw InternalErrorException( "OperatingSystemWindows::GetTemporaryDirectory - Could not get temporary directory.", GetLastError() );
  }
  if ( length >= directory.size() )
  {
    directory.resize( length + 1 );
    length = GetTempPathA( static_cast<DWORD>( directory.size() ), directory.data() );
    if ( 0 == length || length >= directory.size() )
    {
      throw InternalErrorException( "OperatingSystemWindows::GetTemporaryDirectory - Could not read temporary directory.", GetLastError() );
    }
  }

  return std::string( directory.data(), length );
}

std::string OperatingSystemWindows::GetLibraryPath()
{
  DWORD length = GetEnvironmentVariableA( "PATH", nullptr, 0 );
  if ( 0 != length )
  {
    std::vector<char> path( length );
    DWORD copiedLength = GetEnvironmentVariableA( "PATH", path.data(), length );
    if ( 0 == copiedLength || copiedLength >= length )
    {
      throw InternalErrorException( "OperatingSystemWindows::GetLibraryPath - Could not read PATH.", GetLastError() );
    }
    return std::string( path.data(), copiedLength );
  }

  char systemDirectory[MAX_PATH + 1] = { 0 };
  UINT systemDirectoryLength = GetSystemDirectoryA( systemDirectory, sizeof( systemDirectory ) );
  if ( 0 == systemDirectoryLength || systemDirectoryLength >= sizeof( systemDirectory ) )
  {
    throw InternalErrorException( "OperatingSystemWindows::GetLibraryPath - Could not get system directory.", GetLastError() );
  }
  return std::string( systemDirectory, systemDirectoryLength );
}

std::string OperatingSystemWindows::GetCurrentUserName()
{
  char userName[256] = { 0 };
  DWORD length = sizeof( userName );
  if ( !::GetUserNameA( userName, &length ) )
  {
    throw InternalErrorException( "OperatingSystemWindows::GetCurrentUserName - Could not get user name.", GetLastError() );
  }

  return std::string( userName );
}

std::string OperatingSystemWindows::GetUserHomeDirectory()
{
  return GetEnvironmentValue( "USERPROFILE" );
}

std::string OperatingSystemWindows::GetCurrentWorkingDirectory()
{
  DWORD length = GetCurrentDirectoryA( 0, nullptr );
  if ( 0 == length )
  {
    throw InternalErrorException( "OperatingSystemWindows::GetCurrentWorkingDirectory - Could not get current directory.", GetLastError() );
  }

  std::vector<char> directory( length );
  DWORD copiedLength = GetCurrentDirectoryA( length, directory.data() );
  if ( 0 == copiedLength || copiedLength >= length )
  {
    throw InternalErrorException( "OperatingSystemWindows::GetCurrentWorkingDirectory - Could not read current directory.", GetLastError() );
  }

  return std::string( directory.data(), copiedLength );
}

const char* OperatingSystemWindows::GetPathSeparator()
{
  return ";";
}

const char* OperatingSystemWindows::GetLineSeparator()
{
  return "\r\n";
}

const char* OperatingSystemWindows::GetFileSeparator()
{
  return "\\";
}

std::u16string OperatingSystemWindows::GetCanonicalFormUtf16(const JVMX_WIDE_CHAR_TYPE *pRelativePath)
{
  // On Windows, we can assume that wchar_t and char16_t are the same size.
  wchar_t absolutePath[MAX_PATH];

  // Java can send through the string with a leading slash because of how file:\\ type URLs are handled internally 
  if (pRelativePath[0] == u'\\')
  {
    ++pRelativePath;
  }

  DWORD result = GetFullPathName(reinterpret_cast<const wchar_t *>(pRelativePath), MAX_PATH, absolutePath, NULL);
  
  if (0 == result)
  {
    throw InternalErrorException(JVMX_FUNCTION_MESSAGE( " - Could not get absolute path from relative path. " ));
  }

  return std::u16string(reinterpret_cast<const char16_t*>(absolutePath));
}

void OperatingSystemWindows::GetInetAddrAnyIpV4(uint8_t pBytes[4])
{
  JVMX_ASSERT(4 == sizeof(INADDR_ANY));

  uint32_t any = INADDR_ANY;
  memcpy(pBytes, &any, 4);
}

bool OperatingSystemWindows::Ip4StringToBytes(const char* pIPAddress, uint8_t pBytes[4])
{
  unsigned long addr = inet_addr(pIPAddress);
  if (addr == INADDR_ANY || addr == INADDR_NONE)
  {
    return false;
  }

  addr = ntohl(addr);
  memcpy(pBytes, &addr, 4);

  return true;
}