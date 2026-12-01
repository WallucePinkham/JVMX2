#include <thread>
#include <cmath>
#include <memory>
#include <algorithm>

#if defined(_WIN32) || defined(_WIN64)
#include <direct.h>
#elif defined(__linux__)
#include <unistd.h>
#else
#error "Unsupported platform."
#endif

#include <boost/algorithm/string.hpp>

#include <wallaroo/registered.h>
#include <wallaroo/catalog.h>

#include "GlobalConstants.h"

#include "ILogger.h"
#include "IVirtualMachineState.h"
#include "IClassLibrary.h"

#include "InvalidStateException.h"
#include "InvalidArgumentException.h"
#include "AssertionFailedException.h"
#include "InternalErrorException.h"

#include "OsFunctions.h"
#include "ObjectReference.h"

#include "JavaClass.h"
#include "DefaultClassLoader.h"

#include "JavaNativeInterface.h"
//#include "jni_internal.h"

#include "HelperVMRuntime.h"
#include "HelperVMSystem.h"
#include "HelperVMClass.h"
#include "HelperVMThread.h"
#include "HelperVMDouble.h"
#include "HelperVMChannel.h"
#include "HelperVMFile.h"
#include "HelperVMString.h"
#include "HelperVMClassLoader.h"
#include "HelperVMInetAddress.h"
#include "HelperTypes.h"
#include "HelperClasses.h"
#include "HelperConversion.h"

#include "VirtualMachine.h"

#include "FileLogger.h"
#include "ConsoleLogger.h"
#include "AgregateLogger.h"
#include "AsyncLogger.h"

#include "CheneyGarbageCollector.h"

#include "BasicClassLibrary.h"
#include "BasicExecutionEngine.h"
#include "BasicVirtualMachineState.h"
#include "DefaultJavaLangClassList.h"
#include "NativeLibraryContainer.h"
#include "ObjectRegistryLocalMachine.h"
#include "FileSearchPathCollection.h"
#ifdef REDIS_SUPPORT
#include "ObjectRegistryRedis.h"
#include "RedisGarbageCollector.h"
#endif // REDIS_SUPPORT
#include "NotImplementedException.h"
#include "GlobalCatalog.h"
#include "ZipFile.h"
#include "StringPool.h"
#include "ClassLoaderList.h"

WALLAROO_REGISTER(FileLogger, const JVMX_ANSI_CHAR_TYPE*);
WALLAROO_REGISTER(ConsoleLogger);
WALLAROO_REGISTER(AgregateLogger);

//WALLAROO_REGISTER( MallocFreeMemoryManager );
//WALLAROO_REGISTER( SimpleGreedyMemoryManager );
WALLAROO_REGISTER(ObjectRegistryLocalMachine);

WALLAROO_REGISTER(CheneyGarbageCollector, std::shared_ptr<ThreadManager>, size_t);
WALLAROO_REGISTER(BasicExecutionEngine);
WALLAROO_REGISTER(JavaNativeInterface);
WALLAROO_REGISTER(DefaultJavaLangClassList);
WALLAROO_REGISTER(ThreadManager);
WALLAROO_REGISTER(NativeLibraryContainer);
WALLAROO_REGISTER(StringPool);
WALLAROO_REGISTER(FileSearchPathCollection); //TODO: Replace with proper classpath handling
WALLAROO_REGISTER(ClassLoaderList);
#ifdef REDIS_SUPPORT
WALLAROO_REGISTER(RedisGarbageCollector, const std::string&, size_t);
WALLAROO_REGISTER(ObjectRegistryRedis);
#endif

//WALLAROO_REGISTER( VirtualMachine );

static const JavaString c_ProgramStartMethodName = JavaString::FromCString(JVMX_T("main"));
static const JavaString c_ProgramStartMethodType = JavaString::FromCString(JVMX_T("([Ljava/lang/String;)V"));
static const JavaString c_SystemClassInitialisationMethodName = JavaString::FromCString(JVMX_T("initializeSystemClass"));



#ifdef _WIN32
[[deprecated("We should use the separator defined in OSFunctions")]]
const JVMX_CHAR_TYPE c_PathSeparator = JVMX_T('\\');
#else
[[deprecated]]
const JVMX_CHAR_TYPE c_PathSeparator = JVMX_T('/');
#endif

static const size_t c_DefaultGarbageCollectionPoolSize = (1024 * 1024) * 100;

extern const JavaString c_ClassInitialisationMethodType;
extern const JavaString c_ClassInitialisationMethodName;
extern const JavaString c_InstanceInitialisationMethodName;
extern const JavaString c_InstanceInitialisationMethodType;
extern const JavaString c_SyntheticField_ClassName;
extern const JavaString c_JavaLangClassName;

VirtualMachine::VirtualMachine()
{
}

std::string GetMainClassNameFromManifestFile(DataBuffer manifestFileData)
{
  // We assume the manifest file is all text, so this should be safe
  std::string contents(reinterpret_cast<const char*>(manifestFileData.ToByteArray()));

  auto pos = contents.find("Main-Class:");
  if (pos == std::string::npos)
  {
    return "";
  }

  auto startPos = pos + strlen("Main-Class:");
  auto endPos = contents.find("\r\n", startPos);
  if (endPos == std::string::npos)
  {
    endPos = contents.find("\n", startPos);
    if (endPos == std::string::npos)
    {
      endPos = contents.find("\r", startPos);
    }
  }

  std::string result;
  if (endPos != std::string::npos)
  {
    result = contents.substr(startPos, endPos - startPos);
  }
  else
  {
    result = contents.substr(startPos);
  }

  boost::trim(result);
  return result;
}

int VirtualMachine::GetMainClassFromJarFile(const JavaString& fileName, JavaString& mainClassName, DataBuffer& mainClassOuput)
{
  DataBuffer manifestFileData = DataBuffer::EmptyBuffer();

  int zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), "META-INF/MANIFEST.MF", manifestFileData);
  if (zipFileResult == ZIP_COULD_NOT_OPEN_FILE)
  {
    m_pLogger->LogError("Could not open jar file %s: %s", fileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
    return zipFileResult;
  }

  if (zipFileResult == ZIP_FILE_NOT_FOUND)
  {
    zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), "META-INF\\MANIFEST.MF", manifestFileData);
  }

  if (zipFileResult != ZIP_OK)
  {
    m_pLogger->LogError("Could not determine main class from jar file %s : %s", fileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
    return zipFileResult;
  }

  std::string mainClassNameString = GetMainClassNameFromManifestFile(manifestFileData);
  if (mainClassNameString.empty())
  {
    m_pLogger->LogError("Could not determine main class from jar file %s : %s", fileName.ToUtf8String().c_str(), "Could not locate 'Main-Class' specifier.");
    return ZIP_FILE_NOT_FOUND;
  }

  std::string nameWithForwardSlashes = mainClassNameString;
  std::replace(nameWithForwardSlashes.begin(), nameWithForwardSlashes.end(), '.', '/');
  mainClassName = JavaString::FromCString(nameWithForwardSlashes.c_str());
  nameWithForwardSlashes = nameWithForwardSlashes.append(".class");

  zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), nameWithForwardSlashes.c_str(), mainClassOuput);
  if (zipFileResult == ZIP_FILE_NOT_FOUND)
  {
    std::string nameWithBackSlashes = mainClassNameString;
    std::replace(nameWithBackSlashes.begin(), nameWithBackSlashes.end(), '.', '\\');
    nameWithBackSlashes = nameWithBackSlashes.append(".class");

    zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), nameWithBackSlashes.c_str(), mainClassOuput);
    if (zipFileResult != ZIP_OK)
    {
      m_pLogger->LogError("Could not read main class from jar file %s : %s", fileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
      return zipFileResult;
    }
  }


  return zipFileResult;
}

int VirtualMachine::GetMainClassNameFromJarFile(const JavaString& fileName, JavaString& mainClassName)
{
  DataBuffer manifestFileData = DataBuffer::EmptyBuffer();

  int zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), "META-INF/MANIFEST.MF", manifestFileData);
  if (zipFileResult == ZIP_COULD_NOT_OPEN_FILE)
  {
    m_pLogger->LogError("Could not open jar file %s: %s", fileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
    return zipFileResult;
  }

  if (zipFileResult == ZIP_FILE_NOT_FOUND)
  {
    zipFileResult = ZipFile::GetFile(fileName.ToUtf8String().c_str(), "META-INF\\MANIFEST.MF", manifestFileData);
  }

  if (zipFileResult != ZIP_OK)
  {
    m_pLogger->LogError("Could not determine main class from jar file %s : %s", fileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
    return zipFileResult;
  }

  std::string mainClassNameString = GetMainClassNameFromManifestFile(manifestFileData);
  if (mainClassNameString.empty())
  {
    m_pLogger->LogError("Could not determine main class from jar file %s : %s", fileName.ToUtf8String().c_str(), "Could not locate 'Main-Class' specifier.");
    return ZIP_FILE_NOT_FOUND;
  }

  mainClassName = JavaString::FromCString(mainClassNameString.c_str());

  return ZIP_OK;
}

void VirtualMachine::Run(const JavaString& fileName, const std::shared_ptr<IVirtualMachineState>& pInitialState, bool userCode)
{
  try
  {
    if (userCode)
    {
      pInitialState->SetUserCodeStarted();
    }

    JavaString path = JavaString::EmptyString();

    size_t slashPos = fileName.FindLast(c_PathSeparator);
    if (JavaString::NotFound() != slashPos)
    {
      path = fileName.SubString(0, slashPos + 1);
    }

    std::shared_ptr<JavaClass> pClass;
    auto className = GetClassNameFromFileName(fileName);

    pClass = pInitialState->LoadClass(className, false, path);
    pInitialState->InitialiseClass(className);

    //Because this is main(), we need to push an array of strings.
    pInitialState->PushOperand(pInitialState->CreateArray(e_JavaArrayTypes::Reference, 0));

    pInitialState->Execute(*pClass->GetName().get(), c_ProgramStartMethodName, c_ProgramStartMethodType);
  }
  catch (JVMXException& ex)
  {
    pInitialState->Halt(1);
    m_pLogger->LogError(JVMX_FUNCTION_MESSAGE( " - Exception thrown from running virtual machine." ));
    m_pLogger->LogError("\tException Detail:");
    m_pLogger->LogError(ex.what());
  }
}

void VirtualMachine::AddUrlSourceToSystemClassloader(const std::shared_ptr<IVirtualMachineState>& pInitialState, const JavaString &jarFileName, boost::intrusive_ptr<ObjectReference> pApplicationClassLoader)
{
  // Create an instance of a Java URL object to represent the jar file.
  auto pJarFileUrlClass = m_pRuntimeConstantPool->FindClass(JavaString::FromCString(JVMX_T("java/net/URL")));
  auto pJarFileUrl = pInitialState->CreateObject(pJarFileUrlClass);

  // We want to call: new URL(String protocol, String host, String file)
  // Java expects parameters to be pushed left-to-right, then the object reference for constructors.
  // Stack (top to bottom after pushes):
  //   [pJarFileUrl] (URL object, 'this')
  //   [pFile]       (String file)
  //   [pHost]       (String host)
  //   [pProtocol]   (String protocol)

  pInitialState->PushOperand(pJarFileUrl); // 'this' (URL object for constructor)

  boost::intrusive_ptr<ObjectReference> pProtocol = pInitialState->CreateStringObject("file");
  pInitialState->PushOperand(pProtocol); // 1st parameter: protocol

  boost::intrusive_ptr<ObjectReference> pHost = pInitialState->CreateStringObject(JavaString::EmptyString()); // No host for file URLs
  pInitialState->PushOperand(pHost); // 2nd parameter: host

  boost::intrusive_ptr<ObjectReference> pFile = pInitialState->CreateStringObject(jarFileName);
  pInitialState->PushOperand(pFile); // 3rd parameter: file

  pInitialState->Execute(*pJarFileUrlClass->GetName().get(),
    c_InstanceInitialisationMethodName,
    JavaString::FromCString(JVMX_T("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")));

  if (pInitialState->HasExceptionOccurred())
  {
    return;
  }

  // At this point, the URL object is initialized and should be on top of the stack.

#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  if (pInitialState->HasUserCodeStarted())
  {
    pInitialState->LogOperandStack();
    m_pLogger->LogDebug("Added URL %s to system class loader.", jarFileName.ToUtf8String().c_str());
  }
#endif // _DEBUG && defined(JVMX_LOG_VERBOSE)

  // To call addURL(URL url) on the class loader, push the class loader instance.
  // Stack order for instance method:
  //   [pApplicationClassLoader] (this for addURL)
  //   [pJarFileUrl]             (URL parameter)

  pInitialState->PushOperand(pJarFileUrl);

#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  pInitialState->LogOperandStack();
#endif

  pInitialState->Execute(JavaString(JVMX_UTF16_T("java/net/URLClassLoader")), JavaString(JVMX_UTF16_T("addURL")), JavaString(JVMX_UTF16_T("(Ljava/net/URL;)V")));

#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  if (pInitialState->HasUserCodeStarted())
  {
    pInitialState->LogOperandStack();
  }
#endif // _DEBUG && defined(JVMX_LOG_VERBOSE)

}

void VirtualMachine::RunClassName(const JavaString& className,
  const std::shared_ptr<IVirtualMachineState>& pInitialState,
  const std::vector<std::string>& classArguments,
  bool userCode)
{
  try
  {
    DataBuffer mainClassData = DataBuffer::EmptyBuffer();
    if (!className.EndsWith(JVMX_UTF16_T(".jar")))
    {
      return Run(className.Append(JVMX_UTF16_T(".class")), pInitialState, true);
    }

    JavaString jarFileName = className;
    // Get the main class name from the jar file.
    JavaString mainClassName = JavaString::EmptyString();
    int zipFileResult = GetMainClassNameFromJarFile(jarFileName, mainClassName);

    if (zipFileResult != ZIP_OK)
    {
      m_pLogger->LogError("Could not determine main class from jar file %s : %s", jarFileName.ToUtf8String().c_str(), ZipFile::GetError(zipFileResult));
      return;
    }

    std::shared_ptr<JavaClass> pApplicationClassLoaderClass = m_pRuntimeConstantPool->FindClass(DefaultClassLoader::c_ApplicationClassLoaderClassName);
    if (nullptr == pApplicationClassLoaderClass)
    {
#if defined(__linux__)
      const std::string applicationClassName = DefaultClassLoader::c_ApplicationClassLoaderClassName.ToUtf8String();
      InitialiseClass(applicationClassName.c_str(), pInitialState);
#else
      InitialiseClass(DefaultClassLoader::c_ApplicationClassLoaderClassName.ToCharacterArray(), pInitialState);
#endif
      pApplicationClassLoaderClass = m_pRuntimeConstantPool->FindClass(DefaultClassLoader::c_ApplicationClassLoaderClassName);
      if (nullptr == pApplicationClassLoaderClass)
      {
        throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not resolve class for java/lang/ClassLoader." ));
      }
    }

    if (pInitialState->HasExceptionOccurred())
    {
      return;
    }

    if (!pApplicationClassLoaderClass->IsInitialsed())
    {
      pInitialState->InitialiseClass(pApplicationClassLoaderClass);
    }

#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
    //if (pInitialState->HasUserCodeStarted())
    //{
    pInitialState->LogOperandStack();
    //}
#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)

    pInitialState->Execute(*pApplicationClassLoaderClass->GetName().get(), DefaultClassLoader::c_GetClassLoaderMethodName, DefaultClassLoader::c_GetClassLoaderMethodType);

    if (pInitialState->HasExceptionOccurred())
    {
      return;
    }

#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
    //if (pInitialState->HasUserCodeStarted())
    //{
    pInitialState->LogOperandStack();
    //}
#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)

    // The system class loader should now be on the stack.
    auto pSystemClassLoader = boost::dynamic_pointer_cast<ObjectReference>(pInitialState->PeekOperand());
    m_pSystemClassLoader = pSystemClassLoader;

    // Push a copy of the system classloader on to the stack, so that when we call AddUrlSourceToSystemClassloader we have
    // another copy on the stack afterward.
    pInitialState->PushOperand(pInitialState->PeekOperand());

    AddUrlSourceToSystemClassloader(pInitialState, className, boost::dynamic_pointer_cast<ObjectReference>( pInitialState->PeekOperand()));

    if (pInitialState->HasExceptionOccurred())
    {
      return;
    }

    

    // If we have a class loader, we can load the main class.

#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
    if (pInitialState->HasUserCodeStarted())
    {
      pInitialState->LogOperandStack();
    }
#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)

   // m_pSystemClassLoader = boost::dynamic_pointer_cast<ObjectReference>(pInitialState->PeekOperand());

//
//    boost::intrusive_ptr<ObjectReference> pArray = JavaArray::CreateFromCArray(mainClassData.ToByteArray(), mainClassData.GetByteLength());
//
//    boost::intrusive_ptr<ObjectReference> pObject = pInitialState->CreateStringObject(mainClassName);
//    pInitialState->PushOperand(pObject); // name
//    pInitialState->PushOperand(pArray); // data
//    pInitialState->PushOperand(new JavaInteger(JavaInteger::FromHostInt32(0))); // offset
//    pInitialState->PushOperand(new JavaInteger(JavaInteger::FromHostInt32(mainClassData.GetByteLength()))); // len
//
//#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//    if (pInitialState->HasUserCodeStarted())
//    {
//      pInitialState->LogOperandStack();
//      m_pLogger->LogDebug("Executing Application Class Loader to load main class.");
//    }
//#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//
//    pInitialState->Execute(*pApplicationClassLoaderClass->GetName().get(), DefaultClassLoader::c_LoadClassMethodName, DefaultClassLoader::c_LoadClassMethodType);

    // We need to call the loadClass(String name) method on the classloader.
    // Stack order for instance method:
    //   [pApplicationClassLoader] (this for loadClass)
    //   [mainClassName]           (String name)
    
    pInitialState->PushOperand(pInitialState->CreateStringObject(mainClassName));
    
    //pInitialState->SetUserCodeStarted(); // todo: remove later

    auto systemClassLoaderName = pSystemClassLoader->GetContainedObject()->GetClass()->GetName();
    pInitialState->Execute(*systemClassLoaderName, DefaultClassLoader::c_LoadClassMethodName, DefaultClassLoader::c_LoadClassMethodType);

#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
    pInitialState->LogOperandStack();

    if (pInitialState->HasExceptionOccurred())
    {
      return;
    }

    m_pLogger->LogDebug("Executing Main Class.");
#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)

    if (pInitialState->HasExceptionOccurred())
    {
      return;
    }

    // TODO: Pass Command Line Arguments!

    int argumentsCount = classArguments.size();
    auto pArgsArray = pInitialState->CreateArray(e_JavaArrayTypes::Reference, argumentsCount);

    for (int i = 0; i < argumentsCount; ++i)
    {
      auto pStrObj = pInitialState->CreateStringObject(JavaString::FromCString(classArguments.at(i).c_str()));
      pArgsArray->GetContainedArray()->SetAt(i, pStrObj.get());
    }

    pInitialState->PushOperand(pArgsArray);

    if (userCode)
    {
      pInitialState->SetUserCodeStarted();
    }

    pInitialState->Execute(mainClassName, c_ProgramStartMethodName, c_ProgramStartMethodType);
  }
  catch (JVMXException& ex)
  {
    pInitialState->Halt(1);
    m_pLogger->LogError(JVMX_FUNCTION_MESSAGE( " - Exception thrown from running virtual machine." ));
    m_pLogger->LogError("\tException Detail:");
    m_pLogger->LogError(ex.what());
  }
}

//void VirtualMachine::RunClassName(const JavaString& className, 
//                                  const std::shared_ptr<IVirtualMachineState>& pInitialState, 
//                                  const std::vector<std::string> &classArguments,
//                                  bool userCode)
//{
//  try
//  {
//    JavaString mainClassName = className;
//    DataBuffer mainClassData = DataBuffer::EmptyBuffer();
//    if (className.EndsWith(JVMX_T(".jar")))
//    {
//      if (0 != GetMainClassFromJarFile(className, mainClassName, mainClassData))
//      {
//        // Error was logged in GetMainClassFromJarFile()
//        return;
//      }
//    }
//    else
//    {
//      throw NotImplementedException("Not implemented yet.");
//    }
//
//    
//
//    std::shared_ptr<JavaClass> pApplicationClassLoaderClass = m_pRuntimeConstantPool->FindClass(DefaultClassLoader::c_ApplicationClassLoaderClassName);
//    if (nullptr == pApplicationClassLoaderClass)
//    {
//      InitialiseClass(DefaultClassLoader::c_ApplicationClassLoaderClassName.ToCharacterArray(), pInitialState);
//      pApplicationClassLoaderClass = m_pRuntimeConstantPool->FindClass(DefaultClassLoader::c_ApplicationClassLoaderClassName);
//      if (nullptr == pApplicationClassLoaderClass)
//      {
//        throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not resolve class for java/lang/ClassLoader." ));
//      }
//    }
//
//    if (pInitialState->HasExceptionOccurred())
//    {
//      return;
//    }
//
//    if (!pApplicationClassLoaderClass->IsInitialsed())
//    {
//      pInitialState->InitialiseClass(pApplicationClassLoaderClass);
//    }
//
//#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//    //if (pInitialState->HasUserCodeStarted())
//    //{
//    pInitialState->LogOperandStack();
//    //}
//#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//
//    pInitialState->Execute(*pApplicationClassLoaderClass->GetName().get(), DefaultClassLoader::c_GetClassLoaderMethodName, DefaultClassLoader::c_GetClassLoaderMethodType);
//
//    if (pInitialState->HasExceptionOccurred())
//    {
//      return;
//    }
//
//    // If we have a class loader, we can load the main class.
//     
//#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//    if (pInitialState->HasUserCodeStarted())
//    {
//      pInitialState->LogOperandStack();
//    }
//#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//
//    m_pSystemClassLoader = boost::dynamic_pointer_cast<ObjectReference>(pInitialState->PeekOperand());
//
//
//    boost::intrusive_ptr<ObjectReference> pArray = JavaArray::CreateFromCArray(mainClassData.ToByteArray(), mainClassData.GetByteLength());
//
//    boost::intrusive_ptr<ObjectReference> pObject = pInitialState->CreateStringObject(mainClassName);
//    pInitialState->PushOperand(pObject); // name
//    pInitialState->PushOperand(pArray); // data
//    pInitialState->PushOperand(new JavaInteger(JavaInteger::FromHostInt32(0))); // offset
//    pInitialState->PushOperand(new JavaInteger(JavaInteger::FromHostInt32(mainClassData.GetByteLength()))); // len
//
//#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//    if (pInitialState->HasUserCodeStarted())
//    {
//      pInitialState->LogOperandStack();
//      m_pLogger->LogDebug("Executing Application Class Loader to load main class.");
//    }
//#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//
//    pInitialState->Execute(*pApplicationClassLoaderClass->GetName().get(), DefaultClassLoader::c_LoadClassMethodName, DefaultClassLoader::c_LoadClassMethodType);
//
//#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//    if (pInitialState->HasUserCodeStarted())
//    {
//      pInitialState->LogOperandStack();
//    }
//
//    if (pInitialState->HasExceptionOccurred())
//    {
//      return;
//    }
//
//    m_pLogger->LogDebug("Executing Main Class.");
//#endif // defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
//
//    if (pInitialState->HasExceptionOccurred())
//    {
//      return;
//    }
//
//    // TODO: Pass Command Line Arguments!
//
//    int argumentsCount = classArguments.size();
//    auto pArgsArray = pInitialState->CreateArray(e_JavaArrayTypes::Reference, argumentsCount);
//    
//    for (int i = 0; i < argumentsCount; ++i)
//    {
//      auto pStrObj = pInitialState->CreateStringObject(JavaString::FromCString(classArguments.at(i).c_str()));
//      pArgsArray->GetContainedArray()->SetAt(i, pStrObj.get());
//    }
//
//    pInitialState->PushOperand(pArgsArray);
//
//    if (userCode)
//    {
//      pInitialState->SetUserCodeStarted();
//    }
//
//    pInitialState->Execute(mainClassName, c_ProgramStartMethodName, c_ProgramStartMethodType);
//  }
//  catch (JVMXException& ex)
//  {
//    m_pLogger->LogError(JVMX_FUNCTION_MESSAGE( " - Exception thrown from running virtual machine." ));
//    m_pLogger->LogError("\tException Detail:");
//    m_pLogger->LogError(ex.what());
//  }
//}

void VirtualMachine::LoadFile(const JVMX_CHAR_TYPE* pFileName)
{
  if (nullptr == pFileName)
  {
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Filename is empty." ));
  }

  DefaultClassLoader loader;
  std::shared_ptr<JavaClass> classFile = loader.LoadClass(pFileName);
  m_pRuntimeConstantPool->AddClass(classFile);
}

JavaString VirtualMachine::GetClassNameFromFileName(const JavaString& fileName)
{
  size_t dotPos = fileName.FindLast(JVMX_T('.'));
  if (JavaString::NotFound() == dotPos)
  {
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Could not determine class name from filename." ));
  }

  JavaString className = fileName.SubString(0, dotPos);

  size_t slashPos = className.FindLast(c_PathSeparator);
  if (JavaString::NotFound() != slashPos)
  {
    className = className.SubString(slashPos + 1);
  }

  return className;
}

void VirtualMachine::InitialiseClass(const JVMX_CHAR_TYPE* pClassName, const std::shared_ptr<IVirtualMachineState>& pInitialState)
{
  try
  {
    pInitialState->Execute(JavaString::FromCString(pClassName), c_ClassInitialisationMethodName, c_ClassInitialisationMethodType);
  }
  catch (JVMXException& ex)
  {
    std::string msg(JVMX_FUNCTION_MESSAGE( " - Exception thrown from while initializing class: " ));
    std::string classNameUtf8 = HelperConversion::ConvertJVMXCharToUtf8(pClassName);
    msg.append(classNameUtf8);

    m_pLogger->LogError(msg.c_str());
    m_pLogger->LogError("\tException Detail: %s", ex.what());
    throw;
  }
}

void VirtualMachine::RegisterNativeMethods(std::shared_ptr<JavaNativeInterface> pJNI)
{
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMRuntime_insertSystemProperties"), HelperVMRuntime::java_lang_VMRuntime_insertSystemProperties);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMRuntime_mapLibraryName"), HelperVMRuntime::Java_java_lang_VMRuntime_mapLibraryName);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMRuntime_nativeLoad"), HelperVMRuntime::java_lang_VMRuntime_nativeLoad);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMRuntime_runFinalizationForExit"), HelperVMRuntime::java_lang_VMRuntime_runFinalizationForExit);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMRuntime_exit"), HelperVMRuntime::java_lang_VMRuntime_exit);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMSystem_identityHashCode"), HelperVMSystem::java_lang_VMSystem_identityHashCode);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMSystem_arraycopy"), HelperVMSystem::java_lang_VMSystem_arraycopy);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMSystem_isWordsBigEndian"), HelperVMSystem::java_lang_VMSystem_isWordsBigEndian);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMSystem_currentTimeMillis"), HelperVMSystem::java_lang_VMSystem_currentTimeMillis);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_classpath_VMSystemProperties_preInit"), HelperVMSystem::gnu_classpath_VMSystemProperties_preInit);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_forName"), HelperVMClass::java_lang_VMClass_forName);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getName"), HelperVMClass::java_lang_VMClass_getName);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getDeclaredConstructors"), HelperVMClass::java_lang_VMClass_getDeclaredConstructors);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_isArray"), HelperVMClass::java_lang_VMClass_isArray);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_isPrimitive"), HelperVMClass::java_lang_VMClass_isPrimitive);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getClassLoader"), HelperVMClass::java_lang_VMClass_getClassLoader);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getModifiers"), HelperVMClass::java_lang_VMClass_getModifiers);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getComponentType"), HelperVMClass::java_lang_VMClass_getComponentType);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getDeclaredFields"), HelperVMClass::java_lang_VMClass_getDeclaredFields);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getInterfaces"), HelperVMClass::java_lang_VMClass_getInterfaces);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_getSuperclass"), HelperVMClass::java_lang_VMClass_getSuperclass);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_isAssignableFrom"), HelperVMClass::java_lang_VMClass_isAssignableFrom);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClass_isInstance"), HelperVMClass::java_lang_VMClass_isInstance);

  pJNI->RegisterFunction(JavaString(u"Java_java_net_VMInetAddress_lookupInaddrAny"), HelperVMInetAddress::java_net_VMInetAddress_lookupInaddrAny);
  pJNI->RegisterFunction(JavaString(u"Java_java_net_VMInetAddress_getLocalHostname"), HelperVMInetAddress::java_net_VMInetAddress_getLocalHostname);
  pJNI->RegisterFunction(JavaString(u"Java_java_net_VMInetAddress_aton"), HelperVMInetAddress::java_net_VMInetAddress_aton);





  //(Java_java_lang_VMClass_getModifiers)

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClassLoader_getPrimitiveClass"), HelperVMClassLoader::java_lang_VMClassLoader_getPrimitiveClass);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClassLoader_defineClass"), HelperVMClassLoader::java_lang_VMClassLoader_defineClass);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClassLoader_findLoadedClass"), HelperVMClassLoader::java_lang_VMClassLoader_findLoadedClass);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMClassLoader_loadClass"), HelperVMClassLoader::java_lang_VMClassLoader_loadClass);


  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMSecurityManager_currentClassLoader"), VirtualMachine::java_lang_VMSecurityManager_currentClassLoader);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMObject_clone"), VirtualMachine::java_lang_VMObject_clone);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMObject_wait"), VirtualMachine::java_lang_VMObject_wait);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMObject_getClass"), VirtualMachine::java_lang_VMObject_getClass);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMObject_notifyAll"), VirtualMachine::java_lang_VMObject_notifyAll);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMObject_notify"), VirtualMachine::java_lang_VMObject_notify);

  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_initIDs"), HelperVMChannel::gnu_java_nio_VMChannel_initIDs);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_stdin_fd"), HelperVMChannel::gnu_java_nio_VMChannel_stdin_fd);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_stdout_fd"), HelperVMChannel::gnu_java_nio_VMChannel_stdout_fd);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_stderr_fd"), HelperVMChannel::gnu_java_nio_VMChannel_stderr_fd);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_write"), HelperVMChannel::gnu_java_nio_VMChannel_write);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_read"), HelperVMChannel::gnu_java_nio_VMChannel_read);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_close"), HelperVMChannel::gnu_java_nio_VMChannel_close);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_open"), HelperVMChannel::gnu_java_nio_VMChannel_open);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_size"), HelperVMChannel::gnu_java_nio_VMChannel_size);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_java_nio_VMChannel_seek"), HelperVMChannel::gnu_java_nio_VMChannel_seek);



  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_currentThread"), HelperVMThread::java_lang_VMThread_currentThread);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_start"), HelperVMThread::java_lang_VMThread_start);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_sleep"), HelperVMThread::java_lang_VMThread_sleep);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_suspend"), HelperVMThread::java_lang_VMThread_suspend);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_suspend"), HelperVMThread::java_lang_VMThread_resume);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_interrupted"), HelperVMThread::java_lang_VMThread_interrupted);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThread_interrupt"), HelperVMThread::java_lang_VMThread_interrupt);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMDouble_initIDs"), HelperVMDouble::java_lang_Double_initIDs);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMDouble_toString"), HelperVMDouble::java_lang_Double_toString);

  //pJNI->RegisterFunction( JavaString( u"Java_java_lang_reflect_Constructor_constructNative" ), VirtualMachine::java_lang_reflect_Constructor_constructNative );
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_Constructor_getModifiers"), VirtualMachine::java_lang_reflect_Constructor_getModifiers);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMConstructor_construct"), VirtualMachine::java_lang_reflect_VMConstructor_construct);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMConstructor_getParameterTypes"), VirtualMachine::java_lang_reflect_VMConstructor_getParameterTypes);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMConstructor_getModifiersInternal"), VirtualMachine::java_lang_reflect_VMConstructor_getModifiersInternal);

  pJNI->RegisterFunction(JavaString(u"Java_java_io_VMFile_isDirectory"), HelperVMFile::java_io_VMFile_isDirectory);
  pJNI->RegisterFunction(JavaString(u"Java_java_io_VMFile_exists"), HelperVMFile::java_io_VMFile_exists);
  pJNI->RegisterFunction(JavaString(u"Java_java_io_VMFile_toCanonicalForm"), HelperVMFile::java_io_VMFile_toCanonicalForm);

  pJNI->RegisterFunction(JavaString(u"Java_gnu_classpath_VMStackWalker_getClassContext"), VirtualMachine::gnu_classpath_VMStackWalker_getClassContext);
  pJNI->RegisterFunction(JavaString(u"Java_gnu_classpath_VMStackWalker_getClassLoader"), VirtualMachine::gnu_classpath_VMStackWalker_getClassLoader);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThrowable_fillInStackTrace"), VirtualMachine::java_lang_VMThrowable_fillInStackTrace);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMThrowable_getStackTrace"), VirtualMachine::Java_java_lang_VMThrowable_getStackTrace);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMMath_log"), VirtualMachine::java_lang_VMMath_log);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMMath_exp"), VirtualMachine::java_lang_VMMath_exp);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMField_get"), VirtualMachine::java_lang_reflect_VMField_get);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMField_getModifiersInternal"), VirtualMachine::java_lang_reflect_VMField_getModifiersInternal);
  pJNI->RegisterFunction(JavaString(u"Java_java_lang_reflect_VMField_getType"), VirtualMachine::java_lang_reflect_VMField_getType);

  pJNI->RegisterFunction(JavaString(u"Java_java_lang_VMString_intern"), HelperVMString::java_lang_VMString_intern);
}



boost::intrusive_ptr<ObjectReference> VirtualMachine::GetPrimitiveClass(jstring typeAsString, IVirtualMachineState* pVirtualMachineState)
{
  boost::intrusive_ptr<ObjectReference> pTypeNameStringObject = JNIEnvInternal::ConvertJObjectToObjectPointer(typeAsString);
  JavaString finalStringValue = HelperTypes::ExtractValueFromStringObject(pTypeNameStringObject);

  const char* pFinalClassName = GetClassNameFromType(finalStringValue);

  std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(JavaString::FromCString(pFinalClassName));
  return pVirtualMachineState->CreateJavaLangClassFromClassName(pClass->GetName());
}

const char* VirtualMachine::GetPrimitiveClassName(const uint16_t primitiveType)
{
  JavaString longTypeName = JavaString::EmptyString();
  switch (primitiveType)
  {
  case 'Z':
    longTypeName = JavaString::FromCString("boolean");
    break;
  case 'B':
    longTypeName = JavaString::FromCString("byte");
    break;
  case 'C':
    longTypeName = JavaString::FromCString("char");
    break;
  case 'D':
    longTypeName = JavaString::FromCString("double");
    break;
  case 'F':
    longTypeName = JavaString::FromCString("float");
    break;
  case 'I':
    longTypeName = JavaString::FromCString("int");
    break;
  case 'J':
    longTypeName = JavaString::FromCString("long");
    break;
  case 'S':
    longTypeName = JavaString::FromCString("short");
    break;
  case 'V':
    longTypeName = JavaString::FromCString("void");
    break;
  default:
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Type Not found." ));
  }

  return VirtualMachine::GetClassNameFromType(longTypeName);
}

boost::intrusive_ptr<ObjectReference> VirtualMachine::GetPrimitiveClass(jchar chr, IVirtualMachineState* pVirtualMachineState)
{
  const char* pFinalClassName = GetPrimitiveClassName(chr);

  std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(JavaString::FromCString(pFinalClassName));
  return pVirtualMachineState->CreateJavaLangClassFromClassName(pClass->GetName());
}

const char* VirtualMachine::GetClassNameFromType(JavaString finalStringValue)
{
  const char* pFinalClassName = nullptr;
  if (JavaString::FromCString("boolean") == finalStringValue)
  {
    pFinalClassName = "java/lang/Boolean";
  }
  else if (JavaString::FromCString("byte") == finalStringValue)
  {
    pFinalClassName = "java/lang/Byte";
  }
  else if (JavaString::FromCString("char") == finalStringValue)
  {
    pFinalClassName = "java/lang/Character";
  }
  else if (JavaString::FromCString("double") == finalStringValue)
  {
    pFinalClassName = "java/lang/Double";
  }
  else if (JavaString::FromCString("float") == finalStringValue)
  {
    pFinalClassName = "java/lang/Float";
  }
  else if (JavaString::FromCString("int") == finalStringValue)
  {
    pFinalClassName = "java/lang/Integer";
  }
  else if (JavaString::FromCString("long") == finalStringValue)
  {
    pFinalClassName = "java/lang/Long";
  }
  else if (JavaString::FromCString("short") == finalStringValue)
  {
    pFinalClassName = "java/lang/Short";
  }
  else if (JavaString::FromCString("void") == finalStringValue)
  {
    pFinalClassName = "java/lang/Void";
  }
  else
  {
    // TODO: Throw Java Exception Here
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Type Not found." ));
  }

  return pFinalClassName;
}

jobject JNICALL VirtualMachine::java_lang_VMSecurityManager_currentClassLoader(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMSecurityManager_currentClassLoader");
#endif // _DEBUG

  return JNIEnvInternal::ConvertNullPointerToJObject();
}

jobject JNICALL VirtualMachine::java_lang_VMObject_clone(JNIEnv* pEnv, jobject obj, jobject objectToClone)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMObject_clone(objectToClone=0x%p)", objectToClone);
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pObjectToClone = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToClone);
  jmethodID emptyMethodId = nullptr;

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(*pObjectToClone->GetContainedObject()->GetClass()->GetName());
  //if (!pClass->IsInitialsed())
  //{
  //  pVirtualMachineState->InitialiseClass(*pClass->GetName());
  //}

  //jobject newObject = pEnv->NewObject( pEnv, static_cast<jclass>(JNIEnvInternal::ConvertObjectPointerToJObject( pJavaLangClass )), emptyMethodId );
  boost::intrusive_ptr<ObjectReference> pNewOject = pVirtualMachineState->CreateObject(pClass);

  pNewOject->CloneOther(*pObjectToClone);

  return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pNewOject);
}

void JNICALL VirtualMachine::java_lang_VMObject_wait(JNIEnv* pEnv, jobject obj, jobject objectToWaitFor, jlong ms, jint ns)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMObject_wait(objectToWaitFor=0x%p, ms=%lld, ns=%ld)", objectToWaitFor, ms, ns);
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pObjectToWaitFor = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToWaitFor);

#if defined (_DEBUG) && defined (JVMX_LOG_VERBOSE)
  pLogger->LogDebug("Waiting for %s", pObjectToWaitFor->GetContainedObject()->GetClass()->GetName()->ToUtf8String().c_str());
#endif

  pObjectToWaitFor->GetContainedObject()->Wait(JavaLong::FromHostInt64(ms), JavaInteger::FromHostInt32(ns));
}

jobject JNICALL VirtualMachine::java_lang_VMObject_getClass(JNIEnv* pEnv, jobject obj, jobject objectToGetClassFor)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMObject_getClass(%p)", objectToGetClassFor);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToGetClassFor);
  boost::intrusive_ptr<JavaString> pClassName = pObject->GetContainedObject()->GetClass()->GetName();
  boost::intrusive_ptr<ObjectReference> pJavaLangClass = pVirtualMachineState->CreateJavaLangClassFromClassName(pClassName);

  return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pJavaLangClass);
}

void JNICALL VirtualMachine::java_lang_VMObject_notifyAll(JNIEnv* pEnv, jobject obj, jobject objectToNotifyOn)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMObject_notifyAll(%p)", objectToNotifyOn);
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToNotifyOn);
  pObject->GetContainedObject()->NotifyAll();
}

void JNICALL VirtualMachine::java_lang_VMObject_notify(JNIEnv* pEnv, jobject obj, jobject objectToNotifyOn)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMObject_notifyAll(%p)", objectToNotifyOn);
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToNotifyOn);
  pObject->GetContainedObject()->NotifyOne();
}

// jobject JNICALL VirtualMachine::java_lang_reflect_Constructor_constructNative( JNIEnv *pEnv, jobject obj, jarray args, jclass declaringClass, jint slot )
// {
//
// }



std::unique_ptr<jvalue[]> VirtualMachine::ConvertJArrayToArrayOfObjects(jarray args, TypeParser::ParsedMethodType methodType)
{
  JavaArray* pArray = JNIEnvInternal::ConvertJArrayToArrayPointer(args)->GetContainedArray();
  if (pArray->IsNull())
  {
    return nullptr;
  }

  std::unique_ptr<jvalue[]> pResult( new jvalue[pArray->GetNumberOfElements()] );

  if (0 == pArray->GetNumberOfElements())
  {
    pResult = nullptr;
    return pResult;
  }

  JVMX_ASSERT(methodType.parameters.size() == pArray->GetNumberOfElements());
  if (methodType.parameters.size() != pArray->GetNumberOfElements())
  {
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Number of arguments passed does not match number of arguments for the requested method." ));
  }

  for (size_t index = 0; index < pArray->GetNumberOfElements(); ++index)
  {
    IJavaVariableType* pElementValue = pArray->At(index);
    boost::intrusive_ptr<ObjectReference> ref = new ObjectReference(*dynamic_cast<const ObjectReference*>(pElementValue));

    pResult[index] = ConvertJavaVariableToJValue(ref, methodType.parameters[index]);
  }

  return pResult;
}

jvalue VirtualMachine::ConvertJavaVariableToJValue(const boost::intrusive_ptr<IJavaVariableType> pElementValue, boost::intrusive_ptr<JavaString> parameterType)
{
  jvalue newValue = { 0 };
  switch (parameterType->At(0))
  {
  case c_JavaTypeSpecifierBool:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Bool)
    {
      boost::intrusive_ptr<IJavaVariableType> pBool = boost::dynamic_pointer_cast<JavaBool>(pElementValue);
      if (pBool->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected bool but received null." ));
      }

      newValue.z = boost::dynamic_pointer_cast<JavaBool>(pElementValue)->ToBool();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Bool but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierChar:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Char)
    {
      boost::intrusive_ptr<IJavaVariableType> pChar = boost::dynamic_pointer_cast<JavaChar>(pElementValue);
      if (pChar->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected char but received null." ));
      }

      newValue.c = boost::dynamic_pointer_cast<JavaChar>(pElementValue)->ToChar16();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected char but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierFloat:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Float)
    {

      boost::intrusive_ptr<IJavaVariableType> pFloat = boost::dynamic_pointer_cast<JavaFloat>(pElementValue);
      if (pFloat->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected float but received null." ));
      }

      newValue.f = boost::dynamic_pointer_cast<JavaFloat>(pElementValue)->ToHostFloat();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected float but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierDouble:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Double)
    {
      boost::intrusive_ptr<IJavaVariableType> pDouble = boost::dynamic_pointer_cast<JavaDouble>(pElementValue);
      if (pDouble->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Double but received null." ));
      }

      newValue.d = boost::dynamic_pointer_cast<JavaDouble>(pElementValue)->ToHostDouble();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Double but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierByte:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Byte)
    {
      boost::intrusive_ptr<IJavaVariableType> pByte = boost::dynamic_pointer_cast<JavaByte>(pElementValue);
      if (pByte->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Byte but received null." ));
      }

      newValue.b = boost::dynamic_pointer_cast<JavaByte>(pElementValue)->ToHostInt8();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Byte but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierShort:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Short)
    {
      boost::intrusive_ptr<IJavaVariableType> pShort = boost::dynamic_pointer_cast<JavaShort>(pElementValue);
      if (pShort->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Short but received null." ));
      }

      newValue.s = boost::dynamic_pointer_cast<JavaShort>(pElementValue)->ToHostInt16();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Short but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierInteger:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Integer)
    {
      boost::intrusive_ptr<IJavaVariableType> pInteger = boost::dynamic_pointer_cast<JavaInteger>(pElementValue);
      if (pInteger->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Integer but received null." ));
      }

      newValue.i = boost::dynamic_pointer_cast<JavaInteger>(pElementValue)->ToHostInt32();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Integer but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierLong:
  {
    if (pElementValue->GetVariableType() == e_JavaVariableTypes::Long)
    {
      boost::intrusive_ptr<IJavaVariableType> pLong = boost::dynamic_pointer_cast<JavaLong>(pElementValue);
      if (pLong->IsNull())
      {
        throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Long but received null." ));
      }

      newValue.j = boost::dynamic_pointer_cast<JavaLong>(pElementValue)->ToHostInt64();
    }
    else if (pElementValue->GetVariableType() == e_JavaVariableTypes::Object)
    {
      newValue = HelperTypes::Unbox(pElementValue);
    }
    else
    {
      throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Exepected Long but received another variable type." ));
    }
    break;
  }

  case c_JavaTypeSpecifierArray:
  case c_JavaTypeSpecifierReference:
    newValue.l = JNIEnvInternal::ConvertObjectPointerToJObject(nullptr, boost::dynamic_pointer_cast<ObjectReference>(pElementValue));
    break;

  default:
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Unknown type. " ));
    break;
  }

  return newValue;
}

void VirtualMachine::CreateInitialThreadObject(const std::shared_ptr<IVirtualMachineState>& pInitialState)
{
  static const JavaString c_VMThreadClassName = JavaString::FromCString(JVMX_T("java/lang/VMThread"));

  std::shared_ptr<JavaClass> pVMThreadClass = pInitialState->InitialiseClass(c_VMThreadClassName);
  //if (!pVMThreadClass->IsInitialsed())
  //{
  //  pInitialState->InitialiseClass(c_VMThreadClassName);
  //}

  boost::intrusive_ptr<ObjectReference> pVMThread = pInitialState->CreateObject(pVMThreadClass);

  std::shared_ptr<JavaClass> pThreadClass = pInitialState->InitialiseClass(JavaString::FromCString(JVMX_T("java/lang/Thread")));
  boost::intrusive_ptr<ObjectReference> pThread = pInitialState->CreateObject(pThreadClass);

  CallThreadConstructor(pInitialState, pThreadClass, pThread, pVMThread);
  CallVMThreadConstructor(pInitialState, pVMThreadClass, pThread, pVMThread);

  //
  //   pThread->SetField( JavaString::FromCString( JVMX_T( "name" ) ), pInitialState->CreateStringObject( "main" ) );
  //   //pThread->SetField( JavaString::FromCString( JVMX_T( "current" ) ), pThread );
  //   pThread->SetField( JavaString::FromCString( JVMX_T( "priority" ) ), new JavaInteger( JavaInteger::FromHostInt32( 10 ) ) );
  //   pThread->SetField( JavaString::FromCString( JVMX_T( "daemon" ) ), new JavaBool( JavaBool::FromBool( false ) ) );

  std::shared_ptr<JavaClass> pThreadGroupClass = pInitialState->InitialiseClass(JavaString::FromCString(JVMX_T("java/lang/ThreadGroup")));
  boost::intrusive_ptr<ObjectReference> pRootGroup = boost::dynamic_pointer_cast<ObjectReference>(pThreadGroupClass->GetFieldByName(JavaString::FromCString(JVMX_T("root")))->GetStaticValue());

  pThread->GetContainedObject()->SetField(JavaString::FromCString(JVMX_T("group")), pRootGroup);

  m_pThreadManager->AddThread(nullptr, pThread, pInitialState);

  AddThreadToGroup(pInitialState, pThreadGroupClass, pRootGroup, pThread);
  AddToInheritableThreadLocal(pInitialState, pThread);
}

bool endsWith(const std::string& str, const std::string& suffix) {
  if (suffix.size() > str.size()) {
    return false; // Suffix is longer than the string
  }
  return std::equal(suffix.rbegin(), suffix.rend(), str.rbegin());
}

void VirtualMachine::Initialise(const std::string& startingClassfile,
  const std::string& classPath,
  const std::vector<Property>& properties,
  const std::shared_ptr<IVirtualMachineState>& pInitialState)
{
  m_pJNI = std::make_shared<JavaNativeInterface>();
  m_pJNI->SetVMState(pInitialState);
  pInitialState->SetJavaNativeInterface(m_pJNI);

  std::string newClassPath(classPath);
  if (endsWith(startingClassfile, ".jar"))
  {
    newClassPath += OsFunctions::GetInstance().GetPathSeparator();
    newClassPath += startingClassfile;
  }

  pInitialState->SetProperties(newClassPath, properties);

  AddBootstrapPaths();
  AddClassPathToSearchPaths(classPath);

  m_pLogger->LogInformation("JVMX Starting...");
#if defined(_WIN32) || defined(_WIN64)
  auto pCwdBuffer = _getcwd(NULL, 0);
#else
  auto pCwdBuffer = getcwd(NULL, 0);
#endif
  m_pLogger->LogInformation("Current working directory: %s", pCwdBuffer);
  free(pCwdBuffer);

  RegisterNativeMethods(m_pJNI);

  m_pLogger->LogInformation("starting-classfile: %s", startingClassfile.c_str());

  m_pLogger->LogInformation("Initializing system classes...");

  InitialiseClass(JVMX_T("java/lang/Object"), pInitialState);
  InitialiseClass(JVMX_T("java/lang/Class"), pInitialState);
  InitialiseClass(JVMX_T("java/lang/String"), pInitialState);
  InitialiseClass(JVMX_T("java/lang/Thread"), pInitialState);
  InitialiseClass(JVMX_T("java/lang/ThreadGroup"), pInitialState);

  CreateInitialThreadObject(pInitialState);

  InitialiseClass(JVMX_T("java/lang/System"), pInitialState);
  InitialiseClass(JVMX_T("gnu/java/nio/charset/Provider"), pInitialState);
  //java/nio/charset/Charset.forName(ansi); 
  InitialiseClass(JVMX_T("java/util/Locale"), pInitialState);
  //InitialiseClass(JVMX_T("java/nio/charset/Charset"), pInitialState);
  InitialiseClass(JVMX_T("java/lang/ClassLoader"), pInitialState);

  if (pInitialState->HasExceptionOccurred())
  {
    return;
  }

  InitialiseUtf8Charset(pInitialState);

  if (pInitialState->HasExceptionOccurred())
  {
    return;
  }

  // Execute static Provider.provider

  m_pLogger->LogInformation("System classes initialized.");
  m_pLogger->LogInformation("Running initial class...");
}

void VirtualMachine::InitialiseUtf8Charset(const std::shared_ptr<IVirtualMachineState>& pInitialState)
{
  pInitialState->PushOperand(pInitialState->CreateStringObject("UTF-8"));

  const JavaString c_CharsetClassName = JavaString::FromCString(JVMX_T("java/nio/charset/Charset"));
  const JavaString c_CharsetMethodName = JavaString::FromCString(JVMX_T("forName"));
  const JavaString c_CharsetMethodType = JavaString::FromCString(JVMX_T("(Ljava/lang/String;)Ljava/nio/charset/Charset;"));

  pInitialState->Execute(c_CharsetClassName, c_CharsetMethodName, c_CharsetMethodType);

#ifdef _DEBUG
  auto pOp = pInitialState->PeekOperand();
  JVMX_ASSERT(pOp->GetVariableType() == e_JavaVariableTypes::Object);
  auto pObj = boost::dynamic_pointer_cast<ObjectReference>(pOp);
  JVMX_ASSERT(HelperClasses::IsSuperClassOf(pInitialState.get(), &c_CharsetClassName, pObj->GetContainedObject()->GetClass()->GetName().get()));
#endif

  pInitialState->PopOperand();
}

void VirtualMachine::Stop(const std::shared_ptr<IVirtualMachineState>& pInitialState)
{
  try
  {
#ifdef _DEBUG
    m_pLogger->LogInformation("JVMX Shutting down...");
#endif // _DEBUG

    m_pThreadManager->DetachDaemons();

    pInitialState->StartShutdown(0);
    m_pThreadManager->JoinAll();

    m_pLogger->Flush();
    m_pLogger->LogInformation("JVMX Shut down.");
  }
  catch (JVMXException& ex)
  {
    m_pLogger->LogError(JVMX_FUNCTION_MESSAGE( " - Exception thrown while shutting down." ));
    m_pLogger->LogError("\tException Detail: %s", ex.what());
    throw;
  }
}

std::shared_ptr<JavaNativeInterface> VirtualMachine::GetNativeInterface() const
{
  return m_pJNI;
}

boost::intrusive_ptr<ObjectReference> VirtualMachine::GetSystemClassLoader() const
{
  return m_pSystemClassLoader;
}

ThreadInfo VirtualMachine::ReturnCurrentThreadObject() const
{
  return std::move(m_pThreadManager->GetCurrentThreadInfo());
}

void VirtualMachine::AddThread(std::shared_ptr<boost::thread> pNewThread, boost::intrusive_ptr<ObjectReference> pObject, const std::shared_ptr<IVirtualMachineState>& pNewState)
{
  m_pThreadManager->AddThread(pNewThread, pObject, pNewState);
}

void VirtualMachine::SetupDependencies(std::shared_ptr<VirtualMachine> pThis)
{
  GlobalCatalog& mainCatalog = GlobalCatalog::GetInstance();

  std::shared_ptr<AgregateLogger> pLogger = std::make_shared<AgregateLogger>();

  std::shared_ptr<ConsoleLogger> pConsoleLogger = std::make_shared<ConsoleLogger>();
  std::shared_ptr<FileLogger> pFileLogger = std::make_shared<FileLogger>("JVMX_debug.log");
  pFileLogger->SetLogLevel(4);

  pLogger->AddLogger(pConsoleLogger);
  pLogger->AddLogger(pFileLogger);

  m_pLogger = std::make_shared<AsyncLogger>(pLogger);
  m_pThreadManager = std::make_shared<ThreadManager>();
  m_pGarbageCollector = std::make_shared<CheneyGarbageCollector>(m_pThreadManager, c_DefaultGarbageCollectionPoolSize);
  //m_pGarbageCollector = std::make_shared<RedisGarbageCollector>( "fpwalpink1" );
  m_pRuntimeConstantPool = std::make_shared<BasicClassLibrary>();
  m_pEngine = std::make_shared<BasicExecutionEngine>();
  m_pJavaLangClassList = std::make_shared<DefaultJavaLangClassList>();
  m_pNativeLibraryContainer = std::make_shared<NativeLibraryContainer>();
  //m_pObjectRegistry = std::make_shared<ObjectRegistryRedis>();
  m_pObjectRegistry = std::make_shared<ObjectRegistryLocalMachine>();
  m_pBootstrapSearchPathCollection = std::make_shared<FileSearchPathCollection>();
  m_pFileSearchPathCollection = std::make_shared<FileSearchPathCollection>();
  m_pStringPool = std::make_shared<StringPool>();
  m_pClassLoaderList = std::make_shared<ClassLoaderList>();

  // ************************************************************************************
  // If you want to change a mapping, instantiate the new class above, and change it here
  // that way, the code below can stay the same.
  mainCatalog.Add("Logger", m_pLogger);
  mainCatalog.Add("GarbageCollector", m_pGarbageCollector);
  mainCatalog.Add("ClassLibrary", m_pRuntimeConstantPool);
  mainCatalog.Add("ExecutionEngine", m_pEngine);
  mainCatalog.Add("JavaLangClassList", m_pJavaLangClassList);
  mainCatalog.Add("ThreadManager", m_pThreadManager);
  mainCatalog.Add("NativeLibraryContainer", m_pNativeLibraryContainer);
  mainCatalog.Add("ObjectRegistry", m_pObjectRegistry);
  mainCatalog.Add("BootstrapSearchPaths", m_pBootstrapSearchPathCollection);
  mainCatalog.Add("SearchPaths", m_pFileSearchPathCollection);
  mainCatalog.Add("StringPool", m_pStringPool);
  mainCatalog.Add("ClassLoaderList", m_pClassLoaderList);
  // ************************************************************************************
}

std::shared_ptr<VirtualMachine> VirtualMachine::Create()
{
  std::shared_ptr<VirtualMachine> pThis = std::shared_ptr<VirtualMachine>(new VirtualMachine());

  pThis->SetupDependencies(pThis);

  return pThis;
}

jint JNICALL VirtualMachine::java_lang_reflect_Constructor_getModifiers(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_Constructor_getModifiers");
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pConstructorObject = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pClassObject = boost::dynamic_pointer_cast<ObjectReference>(pConstructorObject->GetContainedObject()->GetFieldByName(JavaString::FromCString("clazz")));
  boost::intrusive_ptr<JavaInteger> pSlot = boost::dynamic_pointer_cast<JavaInteger>(pConstructorObject->GetContainedObject()->GetFieldByName(JavaString::FromCString("slot")));

  if (nullptr == pClassObject)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected class object in field 'clazz' of current object." ));
  }

  if (nullptr == pSlot)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected integer in field 'slot' of current object." ));
  }

  boost::intrusive_ptr<JavaString> pClassName = boost::dynamic_pointer_cast<JavaString>(pClassObject->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));
  if (nullptr == pClassName)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Error reading class name of Class object." ));
  }

  std::shared_ptr<JavaClass> pActualClass = pVirtualMachineState->InitialiseClass(*pClassName);
  if (nullptr == pActualClass)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not find the class matching the name of the constructor's class object." ));
  }

  if (!pActualClass->IsInitialsed())
  {
    pVirtualMachineState->InitialiseClass(*pClassName);
  }

  std::shared_ptr<MethodInfo> pMethodInfo = pActualClass->GetMethodByIndex(pSlot->ToHostInt32());
  if (nullptr == pMethodInfo)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not get the method indicated by the relevant slot." ));
  }

  return pMethodInfo->GetFlags() & 0x0FFF;
}

jobject JNICALL VirtualMachine::java_lang_reflect_VMConstructor_construct(JNIEnv* pEnv, jobject obj, jarray args)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMConstructor_construct( 0x%p )", args);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

#if defined (_DEBUG) && defined(JVMX_LOG_VERBOSE)
  pVirtualMachineState->LogOperandStack();
  pVirtualMachineState->LogCallStack();
#endif // _DEBUG

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);
  boost::intrusive_ptr<ObjectReference> pFieldClazz = boost::dynamic_pointer_cast<ObjectReference>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"clazz")));
  boost::intrusive_ptr<JavaInteger> pFieldSlot = boost::dynamic_pointer_cast<JavaInteger>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"slot")));

  boost::intrusive_ptr<JavaString> pClazzName = boost::dynamic_pointer_cast<JavaString>(pFieldClazz->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));

  std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(*pClazzName);
  std::shared_ptr<MethodInfo> pMethodInfo = pClass->GetMethodByIndex(pFieldSlot->ToHostInt32());

  if (!pClass->IsInitialsed())
  {
    pVirtualMachineState->InitialiseClass(*pClass->GetName());
  }

  _jmethodID _methodID = { pMethodInfo };

  std::unique_ptr<jvalue[]> pArgsList = ConvertJArrayToArrayOfObjects(args, TypeParser::ParseMethodType(*pMethodInfo->GetType()));

  return pEnv->NewObjectA(pEnv, static_cast<jclass>(pFieldClazz->ToJObject()), &_methodID, pArgsList.get());
}

boost::intrusive_ptr<ObjectReference> VirtualMachine::BuildParameterArray(TypeParser::ParsedMethodType& methodParams, JNIEnv* pEnv)
{
  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pParameterArray = pVirtualMachineState->CreateArray(e_JavaArrayTypes::Reference, methodParams.parameters.size());

  uint32_t parameterIndex = 0;

#ifdef _DEBUG
  const size_t debugSize = pVirtualMachineState->GetOperandStackSize();
#endif // _DEBUG

  for (auto it = methodParams.parameters.begin(); it != methodParams.parameters.end(); ++it)
  {
    size_t characterIndex = 0;
    char16_t type = (*it)->At(characterIndex);

    if (TypeParser::IsPrimitiveTypeDescriptor(type))
    {
      boost::intrusive_ptr<ObjectReference> pPrimitiveClassObjectPtr = VirtualMachine::GetPrimitiveClass((*it)->At(0), pVirtualMachineState);

      pParameterArray->GetContainedArray()->SetAt(parameterIndex, pPrimitiveClassObjectPtr.get());
    }
    else if (c_JavaTypeSpecifierArray == type)
    {
      auto pJavaLangClassInstance = pVirtualMachineState->CreateJavaLangClassFromClassName(*it);
      pParameterArray->GetContainedArray()->SetAt(parameterIndex, pJavaLangClassInstance.get());

      // Not Implemented yet.
      //JVMX_ASSERT( false );
      //      }
    }
    else if (c_JavaTypeSpecifierReference == type)
    {
      ++characterIndex;
      JavaString className = (*it)->SubString(characterIndex);

      if (className.EndsWith(JVMX_UTF16_T(";")))
      {
        className = className.SubString(0, className.GetLengthInCodePoints() - 1);
      }

      auto pClass = pVirtualMachineState->InitialiseClass(className);
      auto pJavaLangClassInstance = pVirtualMachineState->CreateJavaLangClassFromClassName(pClass->GetName());
      pParameterArray->GetContainedArray()->SetAt(parameterIndex, pJavaLangClassInstance.get());
    }

    ++parameterIndex;
  }

#ifdef _DEBUG
  JVMX_ASSERT(pVirtualMachineState->GetOperandStackSize() == debugSize);
#endif // _DEBUG

  return pParameterArray;
}

jarray JNICALL VirtualMachine::java_lang_reflect_VMConstructor_getParameterTypes(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMConstructor_getParameterTypes");
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);
  boost::intrusive_ptr<ObjectReference> pFieldClazz = boost::dynamic_pointer_cast<ObjectReference>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"clazz")));
  boost::intrusive_ptr<JavaInteger> pFieldSlot = boost::dynamic_pointer_cast<JavaInteger>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"slot")));

  boost::intrusive_ptr<JavaString> pClazzName = boost::dynamic_pointer_cast<JavaString>(pFieldClazz->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));

  std::shared_ptr<JavaClass> pClazzValue = pVirtualMachineState->InitialiseClass(*pClazzName);
  std::shared_ptr<MethodInfo> pMethodInfo = pClazzValue->GetMethodByIndex(pFieldSlot->ToHostInt32());

  TypeParser::ParsedMethodType methodParams = TypeParser::ParseMethodType(*pMethodInfo->GetType());
  boost::intrusive_ptr<ObjectReference> pParameterArray = BuildParameterArray(methodParams, pEnv);

  return JNIEnvInternal::ConvertArrayPointerToJArray(pVirtualMachineState, pParameterArray);
}

jint JNICALL VirtualMachine::java_lang_reflect_VMConstructor_getModifiersInternal(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMConstructor_getModifiersInternal");
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);
  boost::intrusive_ptr<ObjectReference> pFieldClazz = boost::dynamic_pointer_cast<ObjectReference>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"clazz")));
  boost::intrusive_ptr<JavaInteger> pFieldSlot = boost::dynamic_pointer_cast<JavaInteger>(pObject->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"slot")));

  boost::intrusive_ptr<JavaString> pClazzName = boost::dynamic_pointer_cast<JavaString>(pFieldClazz->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));

  std::shared_ptr<JavaClass> pClazzValue = pVirtualMachineState->InitialiseClass(*pClazzName);
  std::shared_ptr<MethodInfo> pMethodInfo = pClazzValue->GetMethodByIndex(pFieldSlot->ToHostInt32());

  return pMethodInfo->GetFlags();
}

void VirtualMachine::CallThreadConstructor(const std::shared_ptr<IVirtualMachineState>& pInitialState, std::shared_ptr<JavaClass>& pThreadClass, boost::intrusive_ptr<ObjectReference> pThread, boost::intrusive_ptr<ObjectReference> pVMThread)
{
  static const JavaString c_MethodType = JavaString::FromCString("(Ljava/lang/VMThread;Ljava/lang/String;IZ)V");
  std::shared_ptr<MethodInfo> pMethodInfo = pInitialState->ResolveMethod(pThreadClass.get(), c_InstanceInitialisationMethodName, c_MethodType);

  if (pMethodInfo->IsSynchronised())
  {
    pInitialState->PushMonitor(pThread->GetContainedObject()->MonitorEnter(pInitialState->GetCurrentClassAndMethodName().ToUtf8String().c_str()));
  }

  pInitialState->PushOperand(pThread);
  pInitialState->PushOperand(pVMThread);
  pInitialState->PushOperand(pInitialState->CreateStringObject("main"));
  pInitialState->PushOperand(boost::intrusive_ptr<IJavaVariableType>(new JavaInteger(JavaInteger::FromHostInt32(10))));
  pInitialState->PushOperand(boost::intrusive_ptr<IJavaVariableType>(new JavaBool(JavaBool::FromBool(false))));

  pInitialState->ExecuteMethod(*pThreadClass->GetName(), c_InstanceInitialisationMethodName, c_MethodType, pMethodInfo);

  // Shouldn't there be a PopMonitor here?
}

void VirtualMachine::CallVMThreadConstructor(const std::shared_ptr<IVirtualMachineState>& pInitialState, std::shared_ptr<JavaClass>& pVMThreadClass, boost::intrusive_ptr<ObjectReference> pThread, boost::intrusive_ptr<ObjectReference> pVMThread)
{
  static const JavaString c_MethodType = JavaString::FromCString("(Ljava/lang/Thread;)V");
  std::shared_ptr<MethodInfo> pMethodInfo = pInitialState->ResolveMethod(pVMThreadClass.get(), c_InstanceInitialisationMethodName, c_MethodType);

  if (pMethodInfo->IsSynchronised())
  {
    pInitialState->PushMonitor(pThread->GetContainedObject()->MonitorEnter(pInitialState->GetCurrentClassAndMethodName().ToUtf8String().c_str()));
  }

  pInitialState->PushOperand(pVMThread);
  pInitialState->PushOperand(pThread);
  pInitialState->ExecuteMethod(*pVMThreadClass->GetName(), c_InstanceInitialisationMethodName, c_MethodType, pMethodInfo);

  // Shouldn't there be a PopMonitor here?
}

void VirtualMachine::AddThreadToGroup(const std::shared_ptr<IVirtualMachineState>& pInitialState, std::shared_ptr<JavaClass>& pThreadGroupClass, boost::intrusive_ptr<ObjectReference> pRootGroup, boost::intrusive_ptr<ObjectReference> pThread)
{
  std::shared_ptr<MethodInfo> pMethodInfo = pInitialState->ResolveMethod(pThreadGroupClass.get(), JavaString::FromCString("addThread"), JavaString::FromCString("(Ljava/lang/Thread;)V"));

  pInitialState->PushOperand(pRootGroup);
  pInitialState->PushOperand(pThread);
  pInitialState->ExecuteMethod(*pThreadGroupClass->GetName(), JavaString::FromCString("addThread"), JavaString::FromCString("(Ljava/lang/Thread;)V"), pMethodInfo);
}

void VirtualMachine::AddToInheritableThreadLocal(const std::shared_ptr<IVirtualMachineState>& pInitialState, boost::intrusive_ptr<ObjectReference> pThread)
{
  std::shared_ptr<JavaClass> pThredLocalClass = pInitialState->InitialiseClass(JavaString::FromCString(JVMX_T("java/lang/InheritableThreadLocal")));
  std::shared_ptr<MethodInfo> pMethodInfo = pInitialState->ResolveMethod(pThredLocalClass.get(), JavaString::FromCString("newChildThread"), JavaString::FromCString("(Ljava/lang/Thread;)V"));

  if (pMethodInfo->IsSynchronised())
  {
    pInitialState->PushMonitor(pThredLocalClass->MonitorEnter(pInitialState->GetCurrentClassAndMethodName().ToUtf8String().c_str()));
  }

  pInitialState->PushOperand(pThread);
  pInitialState->ExecuteMethod(*pThredLocalClass->GetName(), JavaString::FromCString("newChildThread"), JavaString::FromCString("(Ljava/lang/Thread;)V"), pMethodInfo);
}

jarray JNICALL VirtualMachine::gnu_classpath_VMStackWalker_getClassContext(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: gnu_classpath_VMStackWalker_getClassContext");
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pResult = pVirtualMachineState->GetCallStackOfClassObjects();

  return JNIEnvInternal::ConvertArrayPointerToJArray(pVirtualMachineState, pResult);
}

jobject JNICALL VirtualMachine::gnu_classpath_VMStackWalker_getClassLoader(JNIEnv* pEnv, jobject obj, jclass clazz)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: gnu_classpath_VMStackWalker_getClassLoader");
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(clazz);
  boost::intrusive_ptr<ObjectReference> pClassLoader = pVirtualMachineState->GetClassLoaderForClassObject(pObject);

  if (nullptr == pClassLoader)
  {
    return JNIEnvInternal::ConvertNullPointerToJObject();
  }

  return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pClassLoader);
}


jobject JNICALL VirtualMachine::java_lang_VMThrowable_fillInStackTrace(JNIEnv* pEnv, jobject obj, jobject throwAble)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMThrowable_fillInStackTrace(%p)", throwAble);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pArrayOfStackTraceElements = pVirtualMachineState->GetCallStackOfStackTraceElements();
  if (nullptr == pArrayOfStackTraceElements)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected valid array of StaceTraceElement objects." ));
  }

  std::shared_ptr<JavaClass> pClassOfVMThrowable = pVirtualMachineState->InitialiseClass(JavaString::FromCString("java/lang/VMThrowable"));
  if (nullptr == pClassOfVMThrowable)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not load class VMThrowable." ));
  }

  //if (!pClassOfVMThrowable->IsInitialsed())
  //{
  //  pVirtualMachineState->InitialiseClass(*pClassOfVMThrowable->GetName());
  //}

  boost::intrusive_ptr<ObjectReference> pVMThrowable = pVirtualMachineState->CreateObject(pClassOfVMThrowable);

  // TODO: This is not correct. As per the GNU Classpath documentation, this class needs to be customised for the VM
  // For now though, we simply store this in VMData to simulate the correct execution of this method.
  pVMThrowable->GetContainedObject()->SetField(JavaString::FromCString("vmdata"), pArrayOfStackTraceElements);

  return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pVMThrowable);
}

jobject JNICALL VirtualMachine::Java_java_lang_VMThrowable_getStackTrace(JNIEnv* pEnv, jobject obj, jobject throwAble)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: Java_java_lang_VMThrowable_getStackTrace(%p)", throwAble);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pVMThrowable = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);
  if (nullptr == pVMThrowable)
  {
    throw InvalidArgumentException(JVMX_FUNCTION_MESSAGE( " - Expected object pointer to be non-null." ));
  }

  boost::intrusive_ptr<ObjectReference> pArrayOfStackTraceElements = boost::dynamic_pointer_cast<ObjectReference>(pVMThrowable->GetContainedObject()->GetFieldByName(JavaString::FromCString("vmdata")));
  if (nullptr == pArrayOfStackTraceElements)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected valid array of StaceTraceElement objects." ));
  }

  return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pArrayOfStackTraceElements);
}

jdouble JNICALL VirtualMachine::java_lang_VMMath_log(JNIEnv* pEnv, jobject obj, jdouble value)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMMath_log(%f)", value);
#endif // _DEBUG

  return log(value);
}

jdouble JNICALL VirtualMachine::java_lang_VMMath_exp(JNIEnv* pEnv, jobject obj, jdouble value)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_VMMath_log(%f)", value);
#endif // _DEBUG

  return exp(value);
}

jobject JNICALL VirtualMachine::java_lang_reflect_VMField_get(JNIEnv* pEnv, jobject obj, jobject objectToGetValueFrom)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMField_get(%d)", objectToGetValueFrom);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pVMField = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);
  boost::intrusive_ptr<ObjectReference> pObject = JNIEnvInternal::ConvertJObjectToObjectPointer(objectToGetValueFrom);

  boost::intrusive_ptr<ObjectReference> pFieldName = boost::dynamic_pointer_cast<ObjectReference>(pVMField->GetContainedObject()->GetFieldByNameConst(JavaString::FromCString(u"name")));

  //boost::intrusive_ptr<IJavaVariableType> pNameObject = pFieldName->GetContainedObject()->GetFieldByName(JavaString::FromCString(u"value"));

  //boost::intrusive_ptr<ObjectReference> pName = boost::dynamic_pointer_cast<ObjectReference>(pNameObject);
  //JavaString nameAsString = pName->GetContainedArray()->ConvertCharArrayToString();
  JavaString nameAsString = HelperTypes::ExtractValueFromStringObject(pFieldName);

  boost::intrusive_ptr<IJavaVariableType> pValue = nullptr;
  if (pObject->IsNull())
  {
    boost::intrusive_ptr<ObjectReference> pFieldClass = boost::dynamic_pointer_cast<ObjectReference>(pVMField->GetContainedObject()->GetFieldByNameConst(JavaString::FromCString(u"clazz")));
    boost::intrusive_ptr<JavaString> pClassName = boost::dynamic_pointer_cast<JavaString>(pFieldClass->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));

    std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(*pClassName);
    //if (!pClass->IsInitialsed())
    //{
    //  pVirtualMachineState->InitialiseClass(*pClassName);
    //}

    std::shared_ptr<FieldInfo> pFieldInfo = pClass->GetFieldByName(nameAsString);
    JVMX_ASSERT(pFieldInfo->IsStatic());

    pValue = pFieldInfo->GetStaticValue();
  }
  else
  {
    pValue = pObject->GetContainedObject()->GetFieldByNameConst(nameAsString);
  }

  switch (pValue->GetVariableType())
  {
  case e_JavaVariableTypes::Char:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Character");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(C)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(C)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::Byte:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Byte");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(B)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(B)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::Short:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Short");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(S)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(S)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;
  case e_JavaVariableTypes::Integer:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Integer");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(I)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(I)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::Long:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Long");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(J)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(J)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::Float:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Float");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(F)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(F)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;
  case e_JavaVariableTypes::Double:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Double");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(D)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(D)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::String:
    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pVirtualMachineState->CreateStringObject(*boost::dynamic_pointer_cast<JavaString>(pValue)));
    break;

  case e_JavaVariableTypes::Bool:
  {
    static const JavaString c_ResultClassName = JavaString::FromCString(u"java/lang/Boolean");

    pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResultClass = pVirtualMachineState->InitialiseClass(c_ResultClassName);
    auto pResult = pVirtualMachineState->CreateObject(pResultClass);

    auto pMethodInfo = pResultClass->GetMethodByNameAndType(JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(Z)V"));

    pVirtualMachineState->PushOperand(pResult);
    pVirtualMachineState->PushOperand(pValue);
    pVirtualMachineState->ExecuteMethod(c_ResultClassName, JavaString::FromCString(u"<init>"), JavaString::FromCString(u"(Z)V"), pMethodInfo);

    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pResult);
  }
  break;

  case e_JavaVariableTypes::NullReference:
    return JNIEnvInternal::ConvertNullPointerToJObject();
    break;

  case e_JavaVariableTypes::Array:
  case e_JavaVariableTypes::Object:
    return JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, boost::dynamic_pointer_cast<ObjectReference>(pValue));
    break;

  default:
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Unexpected type." ));
  }

  return JNIEnvInternal::ConvertNullPointerToJObject();
}

jint JNICALL VirtualMachine::java_lang_reflect_VMField_getModifiersInternal(JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMField_getModifiersInternal(%d)", obj);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pVMField = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);

  boost::intrusive_ptr<ObjectReference> pJavaLangClass = boost::dynamic_pointer_cast<ObjectReference>(pVMField->GetContainedObject()->GetFieldByName(JavaString::FromCString(JVMX_T("clazz"))));
  if (nullptr == pJavaLangClass)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected class object in field 'clazz' of current object." ));
  }

  boost::intrusive_ptr<JavaString> pClassName = boost::dynamic_pointer_cast<JavaString>(pJavaLangClass->GetContainedObject()->GetJVMXFieldByName(c_SyntheticField_ClassName));
  if (nullptr == pClassName)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Error reading class name of Class object." ));
  }

  std::shared_ptr<JavaClass> pClass = pVirtualMachineState->InitialiseClass(*pClassName);
  if (nullptr == pClass)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not find class." ));
  }

  boost::intrusive_ptr<ObjectReference> pFieldNameObject = boost::dynamic_pointer_cast<ObjectReference>(pVMField->GetContainedObject()->GetFieldByName(JavaString::FromCString(JVMX_T("name"))));
  if (nullptr == pFieldNameObject)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected String object in field 'name' of current object." ));
  }

  JavaString fieldName = HelperTypes::ExtractValueFromStringObject(pFieldNameObject);

  std::shared_ptr<FieldInfo> pFieldInfo = pClass->GetFieldByName(fieldName);
  if (nullptr == pFieldInfo)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Could not find the field on the class object." ));
  }

  return pFieldInfo->GetFlags();
}

jclass VirtualMachine::java_lang_reflect_VMField_getType(struct JNIEnv* pEnv, jobject obj)
{
#if defined(_DEBUG) && defined(JVMX_LOG_VERBOSE)
  std::shared_ptr<ILogger> pLogger = GlobalCatalog::GetInstance().Get("Logger");
  pLogger->LogDebug("*** Inside native Method: java_lang_reflect_VMField_getType(%d)", obj);
#endif // _DEBUG

  JNIEnvExported* pInternal = reinterpret_cast<JNIEnvExported*>(pEnv);
  IVirtualMachineState* pVirtualMachineState = reinterpret_cast<IVirtualMachineState*>(pInternal->m_pInternal);

  boost::intrusive_ptr<ObjectReference> pVMField = JNIEnvInternal::ConvertJObjectToObjectPointer(obj);

  boost::intrusive_ptr<ObjectReference> pJavaLangClass = boost::dynamic_pointer_cast<ObjectReference>(pVMField->GetContainedObject()->GetFieldByName(JavaString::FromCString(JVMX_T("clazz"))));
  if (nullptr == pJavaLangClass)
  {
    throw InvalidStateException(JVMX_FUNCTION_MESSAGE( " - Expected class object in field 'clazz' of current object." ));
  }

  return static_cast<jclass>(JNIEnvInternal::ConvertObjectPointerToJObject(pVirtualMachineState, pJavaLangClass));
}

void VirtualMachine::AddBootstrapPaths()
{
  if (m_pBootstrapSearchPathCollection == nullptr)
  {
    return;
  }

  const JVMX_CHAR_TYPE* fallbacks[] = {
    JVMX_T("classpath/"),
    JVMX_T("../classpath/"),
    JVMX_T("../../classpath/"),
    JVMX_T("JVMX2/classpath/"),
    JVMX_T("../JVMX2/classpath/"),
    JVMX_T("..\\classpath\\"),
    JVMX_T("..\\..\\classpath\\"),
    JVMX_T("..\\JVMX2\\classpath\\"),
    JVMX_T("."),
    JVMX_T(".."),
    JVMX_T("../JVMX2/"),
    JVMX_T("./JVMX2/")
  };

  for (const auto& path : fallbacks)
  {
    m_pBootstrapSearchPathCollection->AddSearchPath(path);
  }
}

void VirtualMachine::AddClassPathToSearchPaths(const std::string& classPath)
{
  if (classPath.empty())
  {
    return;
  }

  std::string sep = OsFunctions::GetInstance().GetPathSeparator();
  std::vector<std::string> separators = { sep, ";", ":" };
  std::vector<std::string> tokens;
  tokens.push_back(classPath);

  for (const auto& s : separators)
  {
    std::vector<std::string> nextTokens;
    for (const auto& token : tokens)
    {
      size_t start = 0;
      size_t end = token.find(s);
      while (end != std::string::npos)
      {
        std::string part = token.substr(start, end - start);
        if (!part.empty())
        {
          nextTokens.push_back(part);
        }
        start = end + s.length();
        end = token.find(s, start);
      }
      std::string lastPart = token.substr(start);
      if (!lastPart.empty())
      {
        nextTokens.push_back(lastPart);
      }
    }
    tokens = nextTokens;
  }

  for (const auto& token : tokens)
  {
    std::string trimmed = token;
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t'))
    {
      trimmed.erase(trimmed.begin());
    }
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t'))
    {
      trimmed.pop_back();
    }

    if (!trimmed.empty() && m_pFileSearchPathCollection != nullptr)
    {
      std::string pathWithSlash = trimmed;
      if (pathWithSlash.back() != '/' && pathWithSlash.back() != '\\')
      {
        pathWithSlash += '/';
      }
      m_pFileSearchPathCollection->AddSearchPath(JavaString::FromCString(pathWithSlash.c_str()).ToCharacterArray());

      std::string cpSubPath = pathWithSlash + "classpath/";
      m_pFileSearchPathCollection->AddSearchPath(JavaString::FromCString(cpSubPath.c_str()).ToCharacterArray());
    }
  }
}

void JvmxAssert(bool cond, const char* description)
{
#ifdef _DEBUG
  if (!cond)
  {
    throw AssertionFailedException(description);
  }
#endif // _DEBUG
}
