
public class TestProperties {
    public static void main(String[] args) {
        // Retrieve and print common system properties
        String classPath = System.getProperty("java.class.path");
        String fileSeparator = System.getProperty("file.separator");
        String osName = System.getProperty("os.name");
        String osArchitecture = System.getProperty("os.arch");
        String osVersion = System.getProperty("os.version");
        String temporaryDirectory = System.getProperty("java.io.tmpdir");
        String libraryPath = System.getProperty("java.library.path");
        String currentDirectory = System.getProperty("user.dir");
        String userName = System.getProperty("user.name");
        String userHome = System.getProperty("user.home");
        String javaVersion = System.getProperty("java.version");
        String javaVendor = System.getProperty("java.vendor");
        String javaHome = System.getProperty("java.home");
        String javaVendorUrl = System.getProperty("java.vendor.url");
        String lineSeparator = System.getProperty("line.separator");
        String pathSeparator = System.getProperty("path.separator");

        if (osName == null || osName.length() == 0
                || osArchitecture == null || osArchitecture.length() == 0
                || osVersion == null || osVersion.length() == 0
                || temporaryDirectory == null || temporaryDirectory.length() == 0
                || libraryPath == null || libraryPath.length() == 0
                || currentDirectory == null || currentDirectory.length() == 0
                || userName == null || userName.length() == 0
                || userHome == null || userHome.length() == 0) {
            throw new RuntimeException("Required host system property is missing");
        }
       
        // Print the properties
        System.out.println("Java Class Path: " + classPath);
        System.out.println("File Separator: " + fileSeparator);
        System.out.println("Operating System Name: " + osName);
        System.out.println("Operating System Architecture: " + osArchitecture);
        System.out.println("Operating System Version: " + osVersion);
        System.out.println("Temporary Directory: " + temporaryDirectory);
        System.out.println("Library Path: " + libraryPath);
        System.out.println("Current Directory: " + currentDirectory);
        System.out.println("User Name: " + userName);
        System.out.println("User Home Directory: " + userHome);
        System.out.println("Java Version: " + javaVersion);
        System.out.println("Java Vendor: " + javaVendor);
        System.out.println("Java Home Directory: " + javaHome);
        System.out.println("Java Vendor URL: " + javaVendorUrl);
        System.out.println("Line Separator: " + lineSeparator);
        System.out.println("Path Separator: " + pathSeparator);
    }
}