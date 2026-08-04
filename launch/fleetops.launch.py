"""Launch FleetOps system."""

from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('port', default_value='8080',
                              description='Web server port'),

        Node(
            package='fleetops',
            executable='fleetops',
            name='fleetops',
            output='screen',
            parameters=[{
                'port': LaunchConfiguration('port'),
            }],
            arguments=['--port', LaunchConfiguration('port')],
        ),
    ])
